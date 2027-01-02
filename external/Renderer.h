#pragma once
#include "NvFlow.h"
#include "Sampling.h"
#include "quick/QuickSR.h"
#include "dx11/SharedFrames.h"
#include "SharedColor.h"
#include "GeometryMidpoint.h"

enum class MotionPath { Geometry, Nvofa, Hlsl, Hybrid };

enum class MotionBackend { Auto, Nvofa2x2, Hlsl };

struct Pipeline {
    Gpu& gpu;
    Size input, output, blocks, area, raster;
    Sampling sampling = Sampling::Native;
    bool nativeScale = false;
    Texture resolved;
    float x, y;
    bool scale, generate;
    Texture current, previous, flow, reverse, middle, enlarged;
    std::unique_ptr<NvFlow> nv;
    Texture geometry, oldGeometry;
    com_ptr<ID3D11PixelShader> sharedColor, geometryMidpoint;
    dx11capture::ipc::Notice latest{};
    bool geometryPair = false;
    struct NeuralFrames {
        QuickSR model;
        Size size;
        Texture now, prior, between, reduced;
        bool ready = false;
        unsigned runs = 0;
    };
    std::unique_ptr<NeuralFrames> sr;
    struct HybridFrames {
        Rife model;
        Texture center, high, later, laterReverse;
        bool laterReady = false;
        unsigned runs = 0, fields = 0;
    };
    std::unique_ptr<HybridFrames> hybrid;

    Pipeline(Gpu& g, Size in, Size out, bool useFsr, bool useFg, MotionBackend backend = MotionBackend::Auto)
        : gpu(g), input(in), output(out),
        blocks{(in.w + 7) / 8, (in.h + 7) / 8}, generate(useFg) {
        double ratio = std::min(double(out.w) / in.w, double(out.h) / in.h);
        area = {UINT(std::lround(in.w * ratio)), UINT(std::lround(in.h * ratio))};
        x = float((out.w - area.w) / 2);
        y = float((out.h - area.h) / 2);
        raster = area;
        nativeScale = scale = useFsr && ratio > 1.0;
        if (scale) enlarged = gpu.make(area);
        current = gpu.make(input, bgra, generate);
        if (generate) {
            previous = gpu.make(input, bgra, true);
            middle = gpu.make(input);
            if (backend != MotionBackend::Hlsl) {
                try {
                    nv = std::make_unique<NvFlow>();
                    nv->open(gpu, input, backend == MotionBackend::Nvofa2x2);
                    flow = gpu.make(nv->field, DXGI_FORMAT_R16G16B16A16_FLOAT);
                    reverse = gpu.make(nv->field, DXGI_FORMAT_R16G16B16A16_FLOAT);
                    printf("Motion: NVOFA %ux%u, bidirectional + occlusion filtering\n", nv->grid, nv->grid);
                } catch (const winrt::hresult_error& e) {
                    printf("NVOFA texture/shader error 0x%08x, falling back.\n", unsigned(e.code().value));
                    nv.reset();
                } catch (const std::exception& e) {
                    printf("NVOFA unavailable (%s), falling back.\n", e.what());
                    nv.reset();
                }
            }
            if (!nv) useHlsl(false);
        }
        setParams();
    }

    static Size workingSize(Size source, Size viewport, Sampling mode) {
        if (mode == Sampling::Native) return viewport;
        Size target = mode == Sampling::QHD ? Size{2560,1440} : Size{3840,2160};
        // Treat 1366x768 and similar one-pixel rounding as 16:9. The final
        // viewport and its bars always match the original game aspect.
        if (std::abs(double(source.w)*9 - double(source.h)*16) > 16) {
            double ratio = std::min(double(target.w)/source.w, double(target.h)/source.h);
            target = {UINT(std::lround(source.w*ratio)), UINT(std::lround(source.h*ratio))};
        }
        if (target.w <= viewport.w || target.h <= viewport.h) return viewport;
        return target;
    }

    void setSampling(Sampling mode) {
        if (sampling == mode) return;
        const auto size = workingSize(input, area, mode);
        const bool extra = size != area;
        // Allocate before switching. Keep the swap chain, frame history and
        // motion estimator alive, even if a larger texture cannot be allocated.
        if (size != raster) {
            auto image = nativeScale || extra ? gpu.make(size) : Texture{};
            auto reduced = extra ? (resolved.tex ? resolved : gpu.make(area)) : Texture{};
            enlarged = std::move(image);
            resolved = std::move(reduced);
        }
        raster = size;
        sampling = mode;
        scale = nativeScale || extra;
        setParams();
    }

    void setHybrid(bool enable) {
        if (enable == bool(hybrid)) return;
        if (!enable) { hybrid.reset(); return; }
        if (!generate || !nv) throw std::runtime_error("Hybrid requires NVOFA");
        auto next = std::make_unique<HybridFrames>();
        next->model.open(gpu);
        next->center = gpu.make(input);
        if (sr) next->high = gpu.make(sr->size);
        next->later = gpu.make(nv->field,DXGI_FORMAT_R16G16B16A16_FLOAT);
        next->laterReverse = gpu.make(nv->field,DXGI_FORMAT_R16G16B16A16_FLOAT);
        hybrid = std::move(next);
    }

    void setQuick(bool enable) {
        if (enable == bool(sr)) return;
        if (enable) {
            auto next = std::make_unique<NeuralFrames>();
            next->model.open(gpu,input);
            next->size = {input.w*3/2,input.h*3/2};
            next->now = gpu.make(next->size);
            if (generate) {
                next->prior = gpu.make(next->size);
                next->between = gpu.make(next->size);
            }
            if (next->size.w > area.w || next->size.h > area.h) next->reduced = gpu.make(area);
            if (hybrid) hybrid->high = gpu.make(next->size);
            sr = std::move(next);
        } else {
            sr.reset();
            if (hybrid) hybrid->high = {};
        }
        setParams();
    }

    // Only advance history after duplicate rejection. The first valid pair
    // after switching can bootstrap its previous endpoint from original RGB.
    void prepareColor(bool pair) {
        if (!sr) return;
        if (pair) {
            if (sr->ready) std::swap(sr->now,sr->prior);
            else {
                sr->model.run(gpu,previous,sr->prior);
                ++sr->runs;
            }
        }
        sr->model.run(gpu,current,sr->now);
        ++sr->runs;
        sr->ready = true;
    }

    void setParams(float phase = .5f) {
        Gpu::Params p{float(input.w), float(input.h), float(area.w), float(area.h), x, y,
            nv ? float(nv->field.w * nv->grid) : 1.f, nv ? float(nv->field.h * nv->grid) : 1.f};
        p.phase = phase;
        const auto work = sr ? sr->size : raster;
        p.workW = float(work.w);
        p.workH = float(work.h);
        p.motionScale = sr ? 2.f/3.f : 1.f;
        gpu.ctx->UpdateSubresource(gpu.params.get(), 0, nullptr, &p, 0, 0);
    }

    void useHlsl(bool preservePair) {
        hybrid.reset();
        nv.reset();
        reverse = {};
        flow = gpu.make(blocks, DXGI_FORMAT_R16G16B16A16_FLOAT);
        if (preservePair) {
            gpu.ctx->GenerateMips(previous.srv.get());
            gpu.ctx->GenerateMips(current.srv.get());
        }
        puts("Motion: HLSL 8x8 block matching");
    }

    void resetShared() {
        latest = {};
        geometryPair = false;
    }

    void pushShared(const dx11capture::ipc::Notice& n, const Texture& atlas) {
        if (!sharedColor)
            check_hresult(gpu.device->CreatePixelShader(g_SharedColor, sizeof(g_SharedColor), nullptr, sharedColor.put()));
        if (n.geometry) {
            if (!geometryMidpoint)
                check_hresult(gpu.device->CreatePixelShader(g_GeometryMidpoint, sizeof(g_GeometryMidpoint),
                                                            nullptr, geometryMidpoint.put()));
            if (!geometry.tex) geometry = gpu.make(input, dx11capture::ipc::format);
            if (!oldGeometry.tex) oldGeometry = gpu.make(input, dx11capture::ipc::format);
        }
        geometryPair = n.geometry && latest.geometry && n.stream == latest.stream &&
                       n.id > latest.id && n.id - latest.id == 1 &&
                       n.stamp > latest.stamp && n.stamp - latest.stamp <= 800000;
        latest = n;
        std::swap(previous, current);
        gpu.draw(sharedColor, current.rtv.get(), input, atlas);
        if (!nv) gpu.ctx->GenerateMips(current.srv.get());
        if (n.geometry) {
            std::swap(oldGeometry, geometry);
            D3D11_BOX bottom{0, input.h, 0, input.w, input.h*2, 1};
            gpu.ctx->CopySubresourceRegion(geometry.tex.get(), 0, 0, 0, 0, atlas.tex.get(), 0, &bottom);
        }
    }

    void push(ID3D11Texture2D* capture, D3D11_BOX crop) {
        resetShared();
        if (generate) std::swap(previous, current);
        gpu.ctx->CopySubresourceRegion(current.tex.get(), 0, 0, 0, 0, capture, 0, &crop);
        if (generate && !nv) gpu.ctx->GenerateMips(current.srv.get());
    }

    // Prepare motion once per source pair. All phases read these same two
    // originals and fields. A synthetic image never becomes a source.
    void estimatePair(const Texture& a,const Texture& b,const Texture& f,const Texture& r) {
        nv->execute(gpu,input,a,b);
        gpu.draw(nv->decode,f.rtv.get(),nv->field,nv->forward,nv->costA);
        gpu.draw(nv->decode,r.rtv.get(),nv->field,nv->backward,nv->costB);
    }

    MotionPath prepareMotion(unsigned rate = 4) {
        if (geometryPair) return MotionPath::Geometry;
        if (hybrid) {
            try {
                auto& h = *hybrid;
                h.model.run(gpu,previous,current,sr ? sr->prior : previous,sr ? sr->now : current,
                            sr ? h.high : h.center,sr ? sr->size : input);
                ++h.runs;
            } catch (const std::exception& e) {
                fprintf(stderr,"RIFE error: %s. Continuing with NVOFA.\n",e.what());
                hybrid.reset();
            }
        }
        if (nv) {
            try {
                if (hybrid) {
                    auto& h = *hybrid;
                    if (rate == 4) {
                        if (sr) gpu.draw(h.model.reduce,h.center.rtv.get(),input,h.high);
                        estimatePair(previous,h.center,flow,reverse);
                        h.laterReady = false;
                        ++h.fields;
                    }
                    return MotionPath::Hybrid;
                }
                estimatePair(previous,current,flow,reverse);
                return MotionPath::Nvofa;
            } catch (const std::exception& e) {
                printf("NVOFA error (%s), falling back for this capture session.\n", e.what());
                useHlsl(true);
                setParams();
            }
        }
        gpu.draw(gpu.findMotion, flow.rtv.get(), blocks, current, previous);
        return MotionPath::Hlsl;
    }

    void synthesize(MotionPath path, float phase) {
        setParams(phase);
        const auto& a = sr ? sr->prior : previous;
        const auto& b = sr ? sr->now : current;
        auto target = (sr ? sr->between : middle).rtv.get();
        auto size = sr ? sr->size : input;
        switch (path) {
        case MotionPath::Hybrid: {
            auto& h = *hybrid;
            const auto& center = sr ? h.high : h.center;
            if (phase == .5f) {
                gpu.ctx->CopyResource((sr ? sr->between : middle).tex.get(),center.tex.get());
                break;
            }
            // The local time in either half interval is 0.5 at 1/4 and 3/4.
            const bool late = phase > .5f;
            // Leave the two earlier presents in the flip queue before asking
            // NVOFA to process the second half. It is never needed for 2x.
            if (late && !h.laterReady) {
                try {
                    estimatePair(h.center,current,h.later,h.laterReverse);
                    h.laterReady = true;
                    ++h.fields;
                } catch (const std::exception& e) {
                    printf("NVOFA error on second half (%s), recovering on HLSL.\n",e.what());
                    useHlsl(true);
                    setParams();
                    gpu.draw(gpu.findMotion,flow.rtv.get(),blocks,current,previous);
                    synthesize(MotionPath::Hlsl,phase);
                    return;
                }
            }
            setParams(2*phase - (late ? 1.f : 0.f));
            gpu.draw(nv->interpolate,target,size,late ? b : center,late ? center : a,
                     late ? h.later : flow,late ? h.laterReverse : reverse);
            break;
        }
        case MotionPath::Geometry:
            gpu.draw(geometryMidpoint, target, size, b, a, geometry, oldGeometry);
            break;
        case MotionPath::Nvofa:
            gpu.draw(nv->interpolate, target, size, b, a, flow, reverse);
            break;
        case MotionPath::Hlsl:
            gpu.draw(gpu.midpoint, target, size, b, a, flow);
            break;
        }
    }

    MotionPath interpolate() {
        auto path = prepareMotion();
        synthesize(path, .5f);
        return path;
    }

    void render(ID3D11RenderTargetView* target, bool synthetic) {
        const auto& frame = synthetic ? middle : current;
        if (area != output) {
            const float black[4]{0,0,0,1};
            gpu.ctx->ClearRenderTargetView(target, black);
        }
        if (sr) {
            const auto& high = synthetic ? sr->between : sr->now;
            if (sr->reduced.tex) {
                gpu.draw(gpu.resolveArea,sr->reduced.rtv.get(),area,high);
                gpu.draw(gpu.sharpen,target,area,sr->reduced,{}, {}, {},x,y);
            } else {
                gpu.draw(sr->size == area ? gpu.sharpen : gpu.copy,target,area,high,{}, {}, {},x,y);
            }
            return;
        }
        if (!scale) {
            gpu.draw(gpu.copy, target, area, frame, {}, {}, {}, x, y);
            return;
        }
        gpu.draw(gpu.upscale, enlarged.rtv.get(), raster, frame);
        if (resolved.tex) gpu.draw(gpu.resolveArea, resolved.rtv.get(), area, enlarged);
        // Sharpen once at final pixel size, before the statistics and cursor.
        gpu.draw(gpu.sharpen, target, area, resolved.tex ? resolved : enlarged, {}, {}, {}, x, y);
    }
};
