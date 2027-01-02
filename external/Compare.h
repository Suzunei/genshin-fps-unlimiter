#pragma once
#include "WindowTest.h"
#include <wincodec.h>
#include <chrono>
#pragma comment(lib, "windowscodecs.lib")

// Opt-in local benchmark only. Save one game frame processed three ways,
// without the stats panel or the standalone pointer. Never capture the desktop.
struct SamplingComparison {
    bool active = false, saved = false, neural = false, motion = false;
    static constexpr bool backends[]{false,true,true,false};
    unsigned runs = 0, ai = 0, fields = 0;
    unsigned step = 0;
    static constexpr Sampling modes[]{Sampling::Native, Sampling::QHD, Sampling::UHD,
                                        Sampling::UHD, Sampling::QHD, Sampling::Native};
    double warm = 0, start = 0, prior = 0;
    Size source{}, screen{};
    UINT submitted = 0, shown = 0;
    bool valid = false;
    std::vector<double> gaps;
    void restart() { start = warm = 0; gaps.clear(); }

    static void savePng(const wchar_t* file, Size size, std::vector<uint32_t> pixels) {
        if (GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES)
            throw std::runtime_error("Comparison image already exists. Use an empty working directory.");
        com_ptr<IWICImagingFactory> factory;
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(factory.put())));
        com_ptr<IWICStream> stream;
        check_hresult(factory->CreateStream(stream.put()));
        check_hresult(stream->InitializeFromFilename(file, GENERIC_WRITE));
        com_ptr<IWICBitmapEncoder> encoder;
        check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
        check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
        com_ptr<IWICBitmapFrameEncode> frame;
        check_hresult(encoder->CreateNewFrame(frame.put(), nullptr));
        check_hresult(frame->Initialize(nullptr));
        check_hresult(frame->SetSize(size.w, size.h));
        auto format = GUID_WICPixelFormat32bppBGRA;
        check_hresult(frame->SetPixelFormat(&format));
        if (format != GUID_WICPixelFormat32bppBGRA) throw std::runtime_error("PNG needs BGRA");
        check_hresult(frame->WritePixels(size.h, size.w*4, size.w*size.h*4,
                                        reinterpret_cast<BYTE*>(pixels.data())));
        check_hresult(frame->Commit());
        check_hresult(encoder->Commit());
    }

    static void snapshot(Pipeline& p) {
        const auto old = p.sampling;
        auto target = p.gpu.make(p.output);
        auto ctx = p.gpu.ctx.get();
        auto query = [&](D3D11_QUERY type) {
            D3D11_QUERY_DESC desc{type,0};
            com_ptr<ID3D11Query> q;
            check_hresult(p.gpu.device->CreateQuery(&desc,q.put()));
            return q;
        };
        auto disjoint = query(D3D11_QUERY_TIMESTAMP_DISJOINT);
        auto a = query(D3D11_QUERY_TIMESTAMP);
        for (unsigned i=0;i<3;++i) {
            p.setSampling(modes[i]);
            p.render(target.rtv.get(),false);
            // Timestamp several short bursts. Read back only after all work
            // was submitted, outside both the timing interval and live trials.
            constexpr int batches = 7, draws = 6;
            std::array<com_ptr<ID3D11Query>,batches> ends;
            for (auto& q : ends) q = query(D3D11_QUERY_TIMESTAMP);
            ctx->Begin(disjoint.get());
            ctx->End(a.get());
            for (auto& q : ends) {
                for (int n=0;n<draws;++n) p.render(target.rtv.get(),false);
                ctx->End(q.get());
            }
            ctx->End(disjoint.get());
            auto pixels = readback(p.gpu,target.tex.get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT stamp{};
            UINT64 first{},last{};
            if (ctx->GetData(disjoint.get(),&stamp,sizeof(stamp),0)==S_OK && !stamp.Disjoint &&
                ctx->GetData(a.get(),&first,sizeof(first),0)==S_OK && stamp.Frequency) {
                std::vector<double> cost;
                for (auto& q : ends) {
                    if (ctx->GetData(q.get(),&last,sizeof(last),0)!=S_OK || last<first) break;
                    cost.push_back(double(last-first)*1000.0/double(stamp.Frequency)/draws);
                    first=last;
                }
                if (cost.size()==batches) {
                    std::sort(cost.begin(),cost.end());
                    printf("RENDER %s %ux%u -> %ux%u: %.3f ms per frame (median of 7 x 6, postprocessing only)\n",
                           samplingName(modes[i]),p.raster.w,p.raster.h,p.area.w,p.area.h,cost[batches/2]);
                }
            }
            savePng(i==0 ? L"native.png" : i==1 ? L"2k.png" : L"4k.png", p.output, std::move(pixels));
        }
        p.setSampling(old);
    }

    static void snapshotQuick(Pipeline& p) {
        auto target = p.gpu.make(p.output);
        savePng(L"source.png",p.input,readback(p.gpu,p.current.tex.get()));
        p.render(target.rtv.get(),false);
        savePng(L"fsr.png",p.output,readback(p.gpu,target.tex.get()));
        try {
            p.setQuick(true);
            p.prepareColor(false);
            p.render(target.rtv.get(),false);
            savePng(L"quick.png",p.output,readback(p.gpu,target.tex.get()));
        } catch (...) {
            p.setQuick(false);
            throw;
        }
        p.setQuick(false);
    }

    static void snapshotMotion(Pipeline& p) {
        // Already presented the pair. Compare the same midpoint using both
        // paths without advancing either history or timing the PNG writes.
        auto target = p.gpu.make(p.output);
        p.synthesize(MotionPath::Hybrid,.5f);
        p.render(target.rtv.get(),true);
        savePng(L"hybrid.png",p.output,readback(p.gpu,target.tex.get()));
        p.estimatePair(p.previous,p.current,p.flow,p.reverse);
        p.synthesize(MotionPath::Nvofa,.5f);
        p.render(target.rtv.get(),true);
        savePng(L"nvofa.png",p.output,readback(p.gpu,target.tex.get()));
    }

    // Observe completed source pairs rather than the number of capture events.
    void sample(Display& d, Pipeline& p, unsigned rate, Sampling& selected, bool& quick, bool& hybrid,
                bool pair) {
        if (!active) return;
        auto baseline = p.nativeScale ? Sampling::Native : Sampling::QHD;
        if (rate != 4 || (motion ? (!quick || !p.sr || !p.nv || p.geometryPair ||
                hybrid != !backends[step] || selected != Sampling::Native) :
                ((neural && !p.scale) || selected != (neural ? baseline : modes[step]) ||
                 quick != (neural && backends[step])))) {
            puts("Comparison cancelled by manual selection.");
            active = false;
            return;
        }
        using Timer = std::chrono::steady_clock;
        const double now = std::chrono::duration<double,std::milli>(Timer::now().time_since_epoch()).count();
        if (saved && (p.input != source || p.output != screen)) {
            puts("Comparison ended because the window dimensions changed.");
            selected = Sampling::Native;
            active = false;
            return;
        }
        if (!warm) { warm = now; return; }
        if (!saved && now-warm > 1400) {
            if (motion && !pair) return;
            source = p.input;
            screen = p.output;
            try {
                if (motion) snapshotMotion(p);
                else if (neural) snapshotQuick(p);
                else snapshot(p);
            } catch (const winrt::hresult_error& e) {
                printf("Comparison snapshot failed (0x%08x), returning to manual controls.\n",unsigned(e.code().value));
                active = false;
                return;
            } catch (const std::exception& e) {
                printf("Comparison snapshot failed: %s\n",e.what());
                active = false;
                return;
            }
            saved = true;
            restart();
            return;
        }
        if (now-warm < 1400) return;
        DXGI_FRAME_STATISTICS stats{};
        if (!start) {
            start = prior = now;
            submitted = d.hud.counters.submitted;
            runs = p.sr ? p.sr->runs : 0;
            ai = p.hybrid ? p.hybrid->runs : 0;
            fields = p.hybrid ? p.hybrid->fields : 0;
            valid = d.swap->GetFrameStatistics(&stats)==S_OK;
            shown = stats.PresentCount;
            return;
        }
        gaps.push_back(double(now-prior));
        prior = now;
        if (now-start < 6000) return;
        const double seconds = double(now-start)/1000.;
        const UINT sent = d.hud.counters.submitted-submitted;
        valid = valid && d.swap->GetFrameStatistics(&stats)==S_OK;
        const UINT displayed = stats.PresentCount-shown;
        valid = valid && displayed && displayed <= sent+4;
        std::sort(gaps.begin(),gaps.end());
        const auto size = p.sr ? p.sr->size : p.raster;
        const auto name = motion ? (hybrid ? "Hybrid" : "NVOFA") :
                          neural ? (quick ? "QuickSR" : "FSR1") : samplingName(selected);
        printf("BENCH %u %s %ux%u %ux %.3fs source=%.2f submit=%.2f displayed=%.2f src_p95=%.1fms max=%.1fms src=%zu inference=%u\n",
               step+1,name,size.w,size.h,rate,seconds,
               double(gaps.size())/seconds,sent/seconds,valid ? displayed/seconds : -1.,
               gaps[(gaps.size()-1)*95/100],gaps.back(),gaps.size(),p.sr ? p.sr->runs-runs : 0u);
        if (motion && p.hybrid) printf("RIFE pairs=%u NVOFA half-intervals=%u\n",
                                      p.hybrid->runs-ai,p.hybrid->fields-fields);
        restart();
        if (++step == (neural || motion ? std::size(backends) : std::size(modes))) {
            active = false;
            puts("BENCH complete. Manual controls active.");
        } else if (motion) hybrid = !backends[step];
        else if (neural) quick = backends[step];
        else selected = modes[step];
    }
};
