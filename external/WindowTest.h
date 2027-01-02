#pragma once
#include "Window.h"
#include "Tests.h"

inline void testFrameHud(Gpu& gpu) {
    HudCounters stats;
    stats.sample(0,true,1000);
    // 60 originals, 240 submitted and only 228 confirmed over one second.
    for (UINT i=1;i<=4;++i) {
        stats.inputs += 15;
        stats.submitted += 60;
        stats.sample(.25*i,true,1000+i*57);
    }
    require(stats.values.input==600 && stats.values.output==2280 && stats.values.confirmed,
            "HUD must distinguish displayed and submitted rates");
    stats.submitted += 30;
    stats.inputs += 15;
    stats.sample(1.25,false,0);
    require(!stats.values.confirmed && stats.values.output==2100, "Missing DXGI statistics mislabeled");
    for (UINT i=1;i<=5;++i) {
        stats.inputs += 15;
        stats.submitted += 30;
        stats.sample(1.25+i*.25,true,i*30);
    }
    require(stats.values.confirmed && stats.values.output==1200, "HUD did not recover at 2x");
    stats.sample(4.,true,200);
    require(stats.values.output<0, "Stale HUD after pause");

    FrameHud hud;
    auto surface = gpu.make({320,92});
    constexpr float bg[]{.25f,.25f,.25f,1.f};
    auto paint = [&](HudValues values) {
        gpu.ctx->ClearRenderTargetView(surface.rtv.get(),bg);
        hud.counters.values = values;
        hud.draw(gpu, surface.rtv.get());
        return readback(gpu, surface.tex.get());
    };
    auto image = paint({600,2398,4,true});
    auto other = paint({600,1196,2,true});
    auto raw = paint({600,2398,4,false});
    auto qhd = paint({600,2398,4,true,Sampling::QHD});
    auto uhd = paint({600,2398,4,true,Sampling::UHD});
    require(paint({600,2398,4,true,Sampling::UHD,true})!=uhd,"QuickSR HUD label missing");
    require(qhd!=uhd && image!=qhd && image!=uhd, "HUD sampling labels missing");
    unsigned labels = 0, digits = 0, rates = 0;
    for (unsigned y=0;y<92;y++) for (unsigned x=0;x<320;x++) {
        unsigned i = y*320+x;
        if (x<12 || y<12 || x>=298 || y>=78)
            require(image[i]==image[0],"HUD changed pixels outside its bounds");
        if (x>=114 && x<219 && y<38) labels += raw[i]!=image[i];
        if (x>=114 && x<219 && y>=38) digits += other[i]!=image[i];
        if (x>=220 && y>=38) rates += other[i]!=image[i];
    }
    require(labels>30 && digits>30 && rates>30,"HUD text or multiplier not drawn");
    require(hud.markIdle(4) && !hud.markIdle(4) && hud.counters.values.output==0 &&
            hud.counters.values.rate==4,"Idle HUD must retain the chosen multiplier");
    require(hud.markIdle(2) && !hud.markIdle(2) && hud.counters.values.rate==2,
            "Idle HUD did not display the manual change");
    hud.reset();
    require(hud.counters.values.input<0 && hud.counters.values.rate==1,"HUD did not reset");
    puts("PASS: HUD 60 in / 228 displayed / 240 sent, fallback label, 2x recovery, bounds and reset.");
}

inline void testSampling(Gpu& gpu) {
    const Size in{1366,768}, out{1920,1080};
    Pipeline p(gpu,in,out,true,true,MotionBackend::Hlsl);
    require(p.area==Size{1920,1079}, "Wrong native viewport");
    require(Pipeline::workingSize({1600,1200},{1440,1080},Sampling::UHD)==Size{2880,2160},
            "4:3 aspect changed");
    require(Pipeline::workingSize(out,{3840,2160},Sampling::QHD)==Size{3840,2160},
            "Sampling lowered the native resolution");
    auto target = gpu.make(out);
    auto frame = gpu.make(in);
    std::vector<UINT> data(in.w*in.h,0xff3060b0u);
    for (UINT y=0;y<in.h;++y) for (UINT x=in.w/2;x<in.w;++x)
        data[y*in.w+x]=((x+y)%3)==0 ? 0xffeeeeeeu : 0xff131313u;
    gpu.ctx->UpdateSubresource(frame.tex.get(),0,nullptr,data.data(),in.w*4,0);
    for (int i=0;i<2;++i) p.push(frame.tex.get(),{0,0,0,in.w,in.h,1});
    const auto prior=p.previous.tex.get(), current=p.current.tex.get();
    const auto path=p.prepareMotion();
    p.render(target.rtv.get(),false);
    const auto native=readback(gpu,target.tex.get());
    auto last=native;
    for (auto q : {Sampling::QHD,Sampling::UHD,Sampling::Native}) {
        p.setSampling(q);
        Size size=q==Sampling::Native ? p.area : q==Sampling::QHD ? Size{2560,1440} : Size{3840,2160};
        D3D11_TEXTURE2D_DESC desc{};
        p.enlarged.tex->GetDesc(&desc);
        require(p.raster==size && desc.Width==size.w && desc.Height==size.h,"Incorrect EASU allocation");
        require(prior==p.previous.tex.get() && current==p.current.tex.get(), "Source history lost");
        p.synthesize(path,.25f);
        p.render(target.rtv.get(),true);
        auto image=readback(gpu,target.tex.get());
        require(image[500*1920+400]==0xff3060b0 && image.back()==0xff000000,"Flat color or bars changed");
        p.render(target.rtv.get(),false);
        image=readback(gpu,target.tex.get());
        require(image!=last,"Sampling did not change the high-frequency image");
        require((q==Sampling::Native)==(image==native),"Native round-trip mismatch");
        last=std::move(image);
    }
    Pipeline full(gpu,out,out,true,false);
    auto src = gpu.make(out);
    std::vector<UINT> stripes(out.w*out.h,0xff202020u);
    for (size_t i=0;i<stripes.size();i+=2) stripes[i]=0xffefefefu;
    gpu.ctx->UpdateSubresource(src.tex.get(),0,nullptr,stripes.data(),out.w*4,0);
    full.push(src.tex.get(),{0,0,0,out.w,out.h,1});
    for (auto mode : {Sampling::QHD, Sampling::UHD, Sampling::Native}) {
        full.setSampling(mode);
        full.render(target.rtv.get(),false);
        auto result=readback(gpu,target.tex.get());
        require((mode==Sampling::Native)==(stripes==result),"1080p sampling or 1:1 restore failed");
        if (mode==Sampling::UHD) {
            auto upscaledPixels=readback(gpu,full.enlarged.tex.get());
            auto resolvedPixels=readback(gpu,full.resolved.tex.get());
            for (size_t i=0;i<resolvedPixels.size();i+=137) {
                size_t j = (i/out.w)*4*out.w + 2*(i%out.w);
                int sum = int((upscaledPixels[j]&255)+(upscaledPixels[j+1]&255)+(upscaledPixels[j+3840]&255)+(upscaledPixels[j+3841]&255));
                require(std::abs(4*int(resolvedPixels[i]&255)-sum)<=4,"Incorrect 2:1 area average");
            }
        }
    }
    puts("PASS: 1080p 1:1, independent scale-only, verified 4K 2x2 resolve.");
    puts("PASS: Native -> 2560x1440 -> 3840x2160 -> Native, actual textures, bars, motion history and pixels.");
}

// Exercise real composition without changing the desktop pointer, focus or input.
inline void testMenuPointer(Gpu& gpu, Display& display, Pipeline& pipe, Capture& output) {
    const RECT src{-1200,100,-559,461}, fitted{0,90,1281,811};
    auto check = [&](POINT pt, LONG x, LONG y) {
        auto result = menuPosition(pt, src, fitted);
        require(result.x == x && result.y == y, "Wrong cursor hotspot in fitted viewport");
    };
    check({-1200,100},0,90);
    check({-880,280},640,450);
    check({-560,460},1280,810);
    POINT center = menuPosition({960,540},{277,156,1643,924},{0,0,1920,1079});
    require(center.x==960 && center.y==540, "1366x768 menu center shifted");

    // A desktop theme or remote client can replace IDC_ARROW with a blank
    // cursor. Use a deterministic, local cursor. Never set the system cursor.
    struct TestArrow {
        HCURSOR handle{};
        TestArrow() {
            BYTE mask[128], color[128]{};
            std::fill_n(mask,128,BYTE{0xff});
            for (int y=0;y<24;++y) for (int x=0;x<=y/2;++x) {
                int i = 4*y + x/8;
                BYTE bit = BYTE(0x80 >> (x%8));
                mask[i] &= BYTE(~bit);
                if (x>0 && x<y/2 && y<23) color[i] |= bit;
            }
            handle=CreateCursor(nullptr,0,0,32,32,mask,color);
        }
        ~TestArrow() { if (handle) DestroyCursor(handle); }
    } testArrow;
    auto arrow = testArrow.handle;
    require(arrow != nullptr, "No arrow cursor");
    auto before = display.hud.counters.submitted;
    PointerLayer layer(gpu, display.composition.get(), display.visual.get());
    auto verify = [&](bool left, bool right) {
        auto end = GetTickCount64() + 2000;
        while (GetTickCount64() < end) {
            WaitForSingleObject(output.ready->get(), 25);
            Frame f = output.next();
            if (!f) continue;
            auto texture = Capture::texture(f);
            auto pixels = readback(gpu, texture.get());
            D3D11_TEXTURE2D_DESC d{};
            texture->GetDesc(&d);
            f.Close();
            if (d.Width < 320 || d.Height < 180) continue;
            auto visible = [&](int at) {
                int match = 0;
                for (int y=96; y<160; ++y) for (int x=at-5; x<at+40; ++x)
                    match += ((pixels[y*d.Width+x] ^ pixels[y*d.Width+150]) & 0xffffffu) != 0;
                return match > 15;
            };
            if (visible(60)==left && visible(240)==right) return;
        }
        throw std::runtime_error("Menu pointer movement or removal missing from WGC output");
    };
    layer.move(arrow, {60,110});
    verify(true,false);
    layer.move(arrow, {240,110});
    verify(false,true);
    require(display.hud.counters.submitted == before, "Cursor motion counted as game frames");
    // With the icon still visible, submit four 4x source pairs to the same
    // FSR swap chain and confirm both visual layers survive the new presents.
    require(pipe.scale && pipe.generate && display.visible, "Test needs active upscaling + interpolation");
    for (int pair=0; pair<4; ++pair) {
        const auto path = pipe.prepareMotion();
        for (int i=1; i<=3; ++i) {
            pipe.synthesize(path, float(i)*.25f);
            display.present(pipe, true, 1, 4);
        }
        display.present(pipe, false, 1, 4);
    }
    require(display.visible && display.hud.counters.submitted == before+16,
            "Cursor interrupted the 4x presentation sequence");
    verify(false,true);
    layer.clear();
    verify(false,false);
    puts("PASS: pointer visible throughout FSR + 4x, 12 generated + 4 original presents.");
    puts("PASS: menu cursor mapping, bars, negative origin, static scene movement/removal, unchanged FPS count.");
}

// Capture only the two temporary test windows, never the desktop.
inline void testWindow(Gpu& gpu) {
    const RECT source{40,40,200,130}, dest{40,40,360,220};
    Window sample(source, false);
    sample.show();
    UpdateWindow(sample.hwnd);
    puts("Testing source capture.");
    DwmFlush();
    Capture input(gpu, sample.hwnd);
    Display display(gpu, dest, sample.hwnd);
    Pipeline pipe(gpu, extent(source), extent(dest), true, true);
    auto waitFor = [&](Capture& capture, HWND which, bool paint, DWORD color) {
        bool enabled = true;
        auto limit = GetTickCount64() + 3500;
        while (GetTickCount64() < limit && messages(enabled)) {
            if (paint) {
                HDC dc = GetDC(which);
                RECT r{};
                GetClientRect(which, &r);
                auto brush = CreateSolidBrush(RGB(color >> 16, color >> 8, color));
                FillRect(dc, &r, brush);
                DeleteObject(brush);
                ReleaseDC(which, dc);
                GdiFlush();
            }
            WaitForSingleObject(capture.ready->get(), 30);
            auto f = capture.next();
            if (!f) continue;
            auto tex = Capture::texture(f);
            auto pixels = readback(gpu, tex.get());
            auto crop = clientCrop(which, screenClient(which), f.ContentSize());
            if (crop && (pixels[pixels.size()/2+pixels.size()/8] & 0xffffff) == color) {
                if (paint) {
                    pipe.push(tex.get(), *crop);
                    pipe.push(tex.get(), *crop);
                    pipe.interpolate();
                    display.present(pipe, true);
                }
                f.Close();
                return;
            }
            f.Close();
        }
        throw std::runtime_error(paint ? "Source WGC capture failed" : "Overlay verification failed");
    };
    waitFor(input, sample.hwnd, true, 0x3060b0);
    // Confirm that a fully covered source continues to update independently of our overlay.
    waitFor(input, sample.hwnd, true, 0xad4830);
    // Drive an actual flip-model swap chain at two presents per source.
    // No game windows, capture targets or hotkeys are used for this check.
    display.hud.reset();
    const auto start = GetTickCount64();
    do {
        display.hud.source(display.swap.get(),2,GetTickCount64()*.001);
        display.present(pipe,true,1,2);
        display.present(pipe,false,1,2);
    } while (GetTickCount64()-start < 1600);
    const auto& h = display.hud.counters.values;
    printf("Window HUD: input %.1f | %s %.1f | %ux\n", h.input*.1,
           h.confirmed ? "displayed" : "submitted",h.output*.1,h.rate);
    require(h.input>0 && h.output>0 && h.rate==2,"No running HUD rate");
    puts("Testing presentation.");
    auto overlay = display.window.hwnd;
    require(!sourceInFront(sample.hwnd, overlay), "Overlay started below source");
    HWND focus = GetForegroundWindow();
    // Reproduce a foreground game moving itself to the top of the topmost band.
    sample.show();
    require(sourceInFront(sample.hwnd, overlay), "Test could not raise source");
    Sleep(65);
    display.present(pipe, false);
    require(!sourceInFront(sample.hwnd, overlay), "Overlay did not recover from reordering");
    // Also exercise loss of the topmost flag, e.g. after a display mode switch.
    check_bool(SetWindowPos(overlay, HWND_NOTOPMOST, 0,0,0,0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
    require(sourceInFront(sample.hwnd, overlay), "Test could not demote overlay");
    Sleep(65);
    display.present(pipe, false);
    require(!sourceInFront(sample.hwnd, overlay) && (GetWindowLongPtrW(overlay, GWL_EXSTYLE) & WS_EX_TOPMOST),
            "Overlay did not restore topmost state");
    display.hide();
    sample.show();
    display.present(pipe, false);
    require(IsWindowVisible(overlay) && !sourceInFront(sample.hwnd, overlay), "Overlay did not recover on resume");
    require(GetForegroundWindow() == focus, "Overlay activation changed foreground window");
    puts("PASS: layer order, topmost recovery, resume and focus preservation.");
    // Temporarily make the helper window eligible for WGC during this test.
    SetWindowLongPtrW(overlay, GWL_EXSTYLE, GetWindowLongPtrW(overlay, GWL_EXSTYLE) &
                      ~LONG_PTR(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE));
    DwmFlush();
    Capture output(gpu, overlay);
    display.present(pipe, false);
    waitFor(output, display.window.hwnd, false, 0xad4830);
    testMenuPointer(gpu, display, pipe, output);
    require(GetForegroundWindow()==focus, "Cursor test changed focus");
    display.hide();
    require(!IsWindowVisible(display.window.hwnd), "Failed to hide overlay");
    puts("PASS: WGC source -> GPU interpolation/FSR -> DirectComposition -> WGC output, hide.");
}
