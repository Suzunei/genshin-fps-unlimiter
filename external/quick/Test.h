#pragma once
#include "../Tests.h"
#include <chrono>

inline void testQuick(Gpu& gpu, bool hybrid = false) {
    const Size input{1366,768}, screen{1920,1080};
    auto src = gpu.make(input), out = gpu.make(screen);
    Pipeline p(gpu,input,screen,true,true);
    std::vector<UINT> image(input.w*input.h,0xff3060b0);
    auto push = [&](int offset) {
        for (int y=0;y<int(input.h);++y) for (int x=0;x<int(input.w);++x) {
            double u = x - offset;
            // Broad, uniquely textured cells prevent the OF estimator from
            // picking another period of a repeating sinusoid at full size.
            unsigned cell = unsigned((x-offset+64)/47) + unsigned(y/37)*97;
            cell = (cell ^ (cell >> 3))*2654435761u;
            int c = int(90 + (cell>>25)*.60 + 37*sin(.11*u+.05*y) + 29*cos(.19*u-.08*y) + 20*sin(.039*u+.22*y));
            image[y*input.w+x] = y<100 ? (x>=64 && y>=64 ? 0xffec3147 : 0xff3060b0) :
                                        (0xff000000u | c*0x10101u);
        }
        gpu.ctx->UpdateSubresource(src.tex.get(),0,nullptr,image.data(),input.w*4,0);
        p.push(src.tex.get(),{0,0,0,input.w,input.h,1});
    };
    push(0);
    p.setSampling(Sampling::QHD);
    p.render(out.rtv.get(),false);
    auto fsr = readback(gpu,out.tex.get());
    p.setQuick(true);
    if (hybrid) p.setHybrid(true);
    p.prepareColor(false);
    auto a = readback(gpu,p.sr->now.tex.get());
    // CPU FP32 reference of the 3x3 tile at the red/blue corner. Checks
    // RGB order, unshuffle offsets, all 27 output lanes and FP16 rounding.
    const int reference[9][3]{{214,62,85},{250,55,70},{211,57,92},
                              {243,54,63},{255,37,36},{233,43,57},
                              {214,57,87},{252,52,67},{219,61,86}};
    const UINT stride = p.sr->size.w;
    for (int i=0;i<9;++i) for (int c=0;c<3;++c) {
        auto value = (a[(96+i/3)*stride+96+i%3]>>(16-c*8)) & 255;
        require(abs(int(value)-reference[i][c])<=2,"QuickSR differs from FP32 reference");
    }
    p.render(out.rtv.get(),false);
    require(readback(gpu,out.tex.get())!=fsr,"QuickSR did not affect output");
    push(12);
    p.prepareColor(true);
    auto path = p.prepareMotion();
    require(!hybrid || path==MotionPath::Hybrid,"RIFE did not run");
    if (hybrid) require(p.hybrid->fields==1,"Second optical flow delayed first present");
    for (int phase=1;phase<=3;++phase) {
        p.synthesize(path,phase*.25f);
        auto b=readback(gpu,p.sr->between.tex.get());
        if (hybrid && phase==2)
            require(b==readback(gpu,p.hybrid->high.tex.get()),"Lost RIFE midpoint");
        require(std::equal(a.begin(),a.begin()+130*stride,b.begin()),"QuickSR moved static UI");
        int best=-1;
        double low=1e12;
        for (int delta=0;delta<=18;++delta) {
            double error=0;
            for (int y=250;y<980;y+=5) for (int x=250;x<1800;x+=5) {
                auto i=y*stride+x;
                error+=abs(int(a[i-delta]&255)-int(b[i]&255));
            }
            if (error<low) { low=error; best=delta; }
        }
        printf("QuickSR phase %d/4: shift %d of 18 px\n",phase,best);
        require(abs(best-4.5*phase)<=1.5,"Incorrect QuickSR warp coordinates");
    }
    require(p.sr->runs==2,"Unexpected inference on generated frames");
    if (hybrid) {
        require(p.hybrid->runs==1 && p.hybrid->fields==2,"Unexpected 4x model count");
        require(p.prepareMotion(2)==MotionPath::Hybrid,"RIFE 2x failed");
        p.synthesize(MotionPath::Hybrid,.5f);
        require(p.hybrid->runs==2 && p.hybrid->fields==2,"2x should skip quarter motion");
        p.setHybrid(false);
        require(p.prepareMotion()==MotionPath::Nvofa,"Could not restore NVOFA");
        puts("PASS: RIFE midpoint + two NVOFA half intervals, 2x and restore");
    }

    // Include interop and both conversions. Wait for completion, with no
    // image readback or VSync in the measured interval.
    D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT,0};
    com_ptr<ID3D11Query> done;
    check_hresult(gpu.device->CreateQuery(&desc,done.put()));
    std::vector<double> times;
    using Timer=std::chrono::steady_clock;
    for (int i=0;i<65;++i) {
        auto start=Timer::now();
        p.prepareColor(false);
        gpu.ctx->End(done.get());
        gpu.ctx->Flush();
        HRESULT hr;
        while ((hr=gpu.ctx->GetData(done.get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH))==S_FALSE)
            YieldProcessor();
        check_hresult(hr);
        if (i>=5) times.push_back(std::chrono::duration<double,std::milli>(Timer::now()-start).count());
    }
    std::sort(times.begin(),times.end());
    printf("QuickSR 1366x768 completed GPU round trip incl. interop, n=60: p50=%.3f ms p95=%.3f ms\n",
        times[30],times[56]);
    p.setQuick(false);
    push(0);
    p.render(out.rtv.get(),false);
    require(p.sampling==Sampling::QHD && readback(gpu,out.tex.get())==fsr,"FSR restore mismatch");
    puts("PASS: QuickSR FP16 reference, color, warp, inference count and FSR restore.");
}
