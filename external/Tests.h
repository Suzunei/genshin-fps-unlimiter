#pragma once
#include "Hotkeys.h"
#include <vector>
#include <cstring>
#include <cstdint>

// Full image readback is only used in tests. Live duplicate detection maps one uint.
inline std::vector<uint32_t> readback(Gpu& gpu, ID3D11Texture2D* src) {
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    d.MipLevels = 1;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.BindFlags = d.MiscFlags = 0;
    com_ptr<ID3D11Texture2D> transfer;
    check_hresult(gpu.device->CreateTexture2D(&d, nullptr, transfer.put()));
    gpu.ctx->CopySubresourceRegion(transfer.get(), 0, 0, 0, 0, src, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    std::vector<uint32_t> result(d.Width * d.Height);
    check_hresult(gpu.ctx->Map(transfer.get(), 0, D3D11_MAP_READ, 0, &mapped));
    for (UINT y = 0; y < d.Height; ++y)
        memcpy(result.data() + y*d.Width, static_cast<BYTE*>(mapped.pData) + y*mapped.RowPitch, d.Width*4);
    gpu.ctx->Unmap(transfer.get(), 0);
    return result;
}

inline void require(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
}

inline void testHotkeys() {
    using Keys = DisplayHotkeys;
    for (int mask = 0; mask < 4096; ++mask) {
        const auto available = [&](HWND, int id, UINT mods, UINT key) {
            require(mods == (MOD_ALT | MOD_CONTROL | MOD_NOREPEAT), "Unexpected hotkey modifiers");
            if (id == 1) return bool(mask & (key == VK_F8 ? 1 : 2));
            if (id == 2) return bool(mask & (key == VK_END ? 4 : 8));
            if (id == 4) return bool(mask & (key == VK_F5 ? 64 : 128));
            if (id == 5) return bool(mask & (key == VK_F2 ? 256 : 512));
            if (id == 6) return bool(mask & (key == VK_F1 ? 1024 : 2048));
            require(id == 3, "Invalid shortcut id");
            return bool(mask & (key == VK_F7 ? 16 : 32));
        };
        auto pause = Keys::select(1, available);
        auto exit = Keys::select(2, available);
        auto rate = Keys::select(3, available);
        auto quality = Keys::select(4, available);
        auto backend = Keys::select(5, available);
        auto hybrid = Keys::select(6, available);
        require((hybrid ? hybrid->key : 0) == ((mask & 1024) ? VK_F1 : (mask & 2048) ? VK_INSERT : 0u),
                "Hybrid key selection failed");
        require((backend ? backend->key : 0) == ((mask & 256) ? VK_F2 : (mask & 512) ? VK_F11 : 0u),
                "Backend key selection failed");
        require((quality ? quality->key : 0) == ((mask & 64) ? VK_F5 : (mask & 128) ? VK_F3 : 0u),
                "Sampling key selection failed");
        require((rate ? rate->key : 0) == ((mask & 16) ? VK_F7 : (mask & 32) ? VK_F6 : 0u),
                "Multiplier key selection failed");
        require((pause ? pause->key : 0) == ((mask & 1) ? VK_F8 : (mask & 2) ? VK_F9 : 0u),
                "Pause fallback failed");
        require((exit ? exit->key : 0) == ((mask & 4) ? VK_END : (mask & 8) ? VK_F10 : 0u),
                "Exit fallback failed");
    }
    puts("PASS: all 4096 shortcut availability combinations.");
}

// Known 32 px motion on a linear ramp. The center should be 80 after
// warping, or 64 when rejected and replaced by the current frame.
inline void testOcclusion(Pipeline& p) {
    auto& gpu = p.gpu;
    const Size s = p.input, grid = p.nv->field;
    auto ramp = [&](Texture& target, int offset) {
        std::vector<uint32_t> pixels(s.w * s.h);
        for (UINT i=0; i<pixels.size(); ++i) {
            auto c = std::clamp(int(i % s.w) - offset, 0, 255);
            pixels[i] = 0xff000000u | (c*0x10101u);
        }
        gpu.ctx->UpdateSubresource(target.tex.get(), 0, nullptr, pixels.data(), s.w*4, 0);
    };
    ramp(p.previous, 64);
    ramp(p.current, 96);
    auto forward = gpu.make(grid, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto backward = gpu.make(grid, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto fill = [&](Texture& field, float dx, float cost, bool hole) {
        struct V { float x,y,c,w; };
        std::vector<V> data(grid.w*grid.h);
        for (UINT i=0; i<data.size(); ++i) {
            bool missing = hole && std::abs(int((i % grid.w)*p.nv->grid) - 160) <= 6;
            data[i] = V{missing ? 0.f : dx, 0, cost, 0};
        }
        gpu.ctx->UpdateSubresource(field.tex.get(), 0, nullptr, data.data(), UINT(grid.w*sizeof(V)), 0);
    };
    auto center = [&] {
        gpu.draw(p.nv->interpolate, p.middle.rtv.get(), s, p.current, p.previous, forward, backward);
        return readback(gpu, p.middle.tex.get())[90*s.w + 160] & 255;
    };
    fill(forward,32,0,false);
    fill(backward,-32,0,false);
    require(center() == 80, "Consistent flow rejected");
    fill(backward,32,0,false);
    require(center() == 64, "Inconsistent round trip accepted");
    fill(backward,-32,255,false);
    require(center() == 64, "High cost correspondence accepted");
    fill(backward,-32,0,true);
    require(center() == 80, "Forward-only visibility failed");
    fill(forward,32,0,true);
    fill(backward,-32,0,false);
    require(center() == 80, "Backward-only visibility failed");
    puts("PASS: round trip rejection, cost gate, single-sided occlusion in both directions.");
}

// Exercise displacements outside the old block search radius. Swap direction
// repeatedly to catch stale inputs or reversed bindings after a session rebuild.
inline void testLargeMotion(Pipeline& p) {
    auto& gpu = p.gpu;
    const Size s = p.input;
    auto image = gpu.make(s);
    auto noise = [](UINT x, UINT y) {
        UINT seed = x * 0x5348f2bdu + y * 0xca23dca1u;
        seed ^= seed >> 16; seed *= 0x7feb352du;
        seed ^= seed >> 15; seed *= 0x846ca68bu;
        return (seed ^ (seed >> 16)) & 255u;
    };
    auto push = [&](int offset) {
        std::vector<uint32_t> pixels(s.w*s.h);
        for (UINT y=0; y<s.h; ++y) for (UINT x=0; x<s.w; ++x) {
            UINT u = x + 80 - offset, v = y + 40 - offset / 4;
            auto c = (noise(u,v) + 2*noise(u/7,v/7) + 4*noise(u/26,v/26))/7;
            pixels[y*s.w+x] = 0xff000000u | (c*0x10101u);
        }
        gpu.ctx->UpdateSubresource(image.tex.get(), 0, nullptr, pixels.data(), s.w*4, 0);
        p.push(image.tex.get(), {0,0,0,s.w,s.h,1});
    };
    auto verify = [&](const Texture& field, int expected) {
        auto vectors = readback(gpu, field.tex.get());
        UINT correct = 0, total = 0;
        const auto grid = p.nv->grid;
        for (UINT y=32; y<s.h-32; y+=grid) for (UINT x=60; x<s.w-60; x+=grid) {
            auto packed = vectors[(y/grid)*p.nv->field.w + x/grid];
            float dx = int16_t(packed & 65535) / 32.f, dy = int16_t(packed >> 16) / 32.f;
            if (std::abs(dx-expected) < 1.5f && std::abs(dy-expected/4) < 1.5f) ++correct;
            ++total;
        }
        require(correct > total * .75, "Wrong NVOFA direction or stale flow");
    };
    push(0);
    for (int step : {36, -36, 36, -36}) {
        push(step > 0 ? 36 : 0);
        p.interpolate();
        require(p.nv != nullptr, "Unexpected fallback during bidirectional test");
        verify(p.nv->forward, step);
        verify(p.nv->backward, -step);
    }
    puts("PASS: alternating +/-36px horizontal, +/-9px vertical flow in both directions.");
}

inline void testPipeline(Gpu& gpu, MotionBackend backend, bool strict = false) {
    bool tryNv = backend != MotionBackend::Hlsl;
    constexpr Size in{320,180}, out{640,400};
    auto input = gpu.make(in), target = gpu.make(out);
    Pipeline p(gpu, in, out, true, true, backend);
    if (tryNv && !p.nv) {
        require(!strict, "This test requires working NVOFA hardware");
        puts("SKIP: NVOFA unavailable. HLSL fallback selected.");
        return;
    }
    require(bool(p.nv) == tryNv, "Backend selection failed");
    // A translated, textured field with a fixed HUD strip.
    auto pattern = [](int offset) {
        std::vector<uint32_t> pixels(320*180);
        for (int y=0; y<180; ++y) for (int x=0; x<320; ++x) {
            double u = x - offset;
            int c = int(128 + 53*std::sin(.11*u + .05*y) + 40*std::cos(.19*u - .08*y)
                       + 29*std::sin(.039*u + .22*y));
            pixels[y*320+x] = y < 24 ? 0xff3060b0u : 0xff000000u | (c*0x10101u);
        }
        return pixels;
    };
    auto push = [&](const std::vector<uint32_t>& data) {
        gpu.ctx->UpdateSubresource(input.tex.get(), 0, nullptr, data.data(), in.w*4, 0);
        p.push(input.tex.get(), {0,0,0,in.w,in.h,1});
    };
    auto a = pattern(0), b = pattern(12), expected = pattern(6);
    push(a);
    push(a);
    p.interpolate();
    require(readback(gpu, p.middle.tex.get()) == a, "Static frame changed");
    push(b);
    auto path = p.prepareMotion();
    for (int step = 1; step <= 3; ++step) {
        p.synthesize(path, step * .25f);
        auto pixels = readback(gpu, p.middle.tex.get());
        require(std::equal(a.begin(), a.begin()+20*320, pixels.begin()), "4x moved HUD");
        // A 12-pixel pan must sample the pattern at +3, +6, +9 in order.
        double best = 1e9;
        int position = -1;
        for (int offset=0; offset<=12; ++offset) {
            auto truth = pattern(offset);
            double mae = 0;
            for (int y=40; y<160; ++y) for (int x=32; x<288; ++x) {
                int i = y*320+x;
                mae += std::abs(int(pixels[i]&255) - int(truth[i]&255));
            }
            mae /= (120*256);
            if (mae < best) { best = mae; position = offset; }
        }
        printf("4x t=%.2f: offset %d px, MAE %.3f\n", step*.25, position, best);
        require(position == 3*step && best < 6., "Incorrect 4x phase");
    }
    p.synthesize(path, .5f);
    require(bool(p.nv) == tryNv, "Unexpected fallback during real NVOFA execution");
    auto mid = readback(gpu, p.middle.tex.get());
    double sum = 0, baseline = 0;
    int n = 0;
    for (int y=40; y<160; ++y) for (int x=32; x<288; ++x) {
        int i = y*320+x, truth = expected[i] & 255;
        sum += std::abs(int(mid[i] & 255) - truth);
        baseline += std::abs((int(a[i] & 255) + int(b[i] & 255))*.5 - truth);
        ++n;
    }
    printf("12px translation: midpoint MAE %.3f, simple blend MAE %.3f (8-bit)\n", sum/n, baseline/n);
    require(sum < baseline * .65, "Motion compensation failed");
    require(std::equal(a.begin(), a.begin() + 20*320, mid.begin()), "Stationary HUD changed");
    p.render(target.rtv.get(), true);
    auto result = readback(gpu, target.tex.get());
    require(result[0] == 0xff000000 && result.back() == 0xff000000, "Letterbox failed");
    require(result[32*640+200] == 0xff3060b0, "FSR uniform area changed");
    require(result[200*640+300] != result[200*640+315], "FSR image missing");
    auto cut = std::vector<uint32_t>(in.w * in.h, 0xfff41018);
    push(cut);
    p.interpolate();
    require(readback(gpu, p.middle.tex.get()) == cut, "Scene cut retained old pixels");
    if (tryNv) {
        require(p.nv != nullptr, "Unexpected fallback on scene change");
        testLargeMotion(p);
        testOcclusion(p);
        // Only the test session receives the simulated driver error.
        push(a);
        push(b);
        puts("TEST: simulating NvOFExecute failure for a captured pair.");
        p.nv->api.nvOFExecute = [](NvOFHandle, const NV_OF_EXECUTE_INPUT_PARAMS*, NV_OF_EXECUTE_OUTPUT_PARAMS*) {
            return NV_OF_ERR_GENERIC;
        };
        p.interpolate();
        require(!p.nv, "Runtime fallback did not switch to HLSL");
        auto fallback = readback(gpu, p.middle.tex.get());
        push(a);
        push(b);
        p.interpolate();
        require(fallback == readback(gpu, p.middle.tex.get()) && fallback != b && fallback != a,
                "First HLSL frame did not preserve the captured pair");
        puts("PASS: failure recovery preserved both sources and continued on HLSL.");
    }
    Pipeline only(gpu, in, in, false, false);
    require(!only.nv, "Unexpected hardware flow without frame generation");
    gpu.ctx->UpdateSubresource(input.tex.get(), 0, nullptr, a.data(), in.w*4, 0);
    only.push(input.tex.get(), {0,0,0,in.w,in.h,1});
    only.render(input.rtv.get(), false);
    require(readback(gpu, input.tex.get()) == a, "1:1 copy failed");
    puts("PASS: static, motion, HUD, FSR 1 EASU + RCAS, aspect ratio, cut, 1:1.");
}
