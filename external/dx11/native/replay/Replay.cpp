// Offline D3D11 replay only. All COM objects belong to the replay device.
// Never dereference a pointer recorded in the original application.
#include "../NativeLayer.h"
#include "../NativeHooks.h"
#include <DirectXPackedVector.h>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using namespace dx11capture;

struct Staging {
    ComPtr<ID3D11Texture2D> tex;
    D3D11_TEXTURE2D_DESC desc{};
    void copy(ID3D11DeviceContext* ctx,ID3D11ShaderResourceView* view,DXGI_FORMAT expected) {
        ComPtr<ID3D11Resource> res;
        ComPtr<ID3D11Texture2D> src;
        view->GetResource(&res);
        winrt::check_hresult(res.As(&src));
        D3D11_TEXTURE2D_DESC d{};
        src->GetDesc(&d);
        if (d.Format!=expected) winrt::throw_hresult(DXGI_ERROR_UNSUPPORTED);
        if (!tex || d.Width!=desc.Width || d.Height!=desc.Height) {
            ComPtr<ID3D11Device> dev;
            ctx->GetDevice(&dev);
            d.Usage=D3D11_USAGE_STAGING;
            d.BindFlags=d.MiscFlags=0;
            d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            winrt::check_hresult(dev->CreateTexture2D(&d,nullptr,&tex));
            desc=d;
        }
        ctx->CopyResource(tex.Get(),src.Get());
    }
};

struct Read {
    ID3D11DeviceContext* ctx;
    ID3D11Texture2D* tex;
    D3D11_MAPPED_SUBRESOURCE data{};
    Read(ID3D11DeviceContext* c, Staging& s):ctx(c),tex(s.tex.Get()) {
        winrt::check_hresult(ctx->Map(tex,0,D3D11_MAP_READ,0,&data));
    }
    ~Read() { ctx->Unmap(tex,0); }
    const BYTE* row(UINT y) const {return static_cast<const BYTE*>(data.pData)+size_t(y)*data.RowPitch;}
};

struct Stats {
    UINT w=0,h=0,finite=0,nonzero=0,moving=0;
    float nearZ=1,farZ=0,peak=0,peakX=0,peakY=0;
    double sumX=0,sumY=0;
};

// Only dump explicitly selected frames, tightly packed without GPU row pitch.
bool selected(unsigned number) {
    char list[256]{};
    DWORD n=GetEnvironmentVariableA("NATIVE_REPLAY_SAMPLES",list,sizeof(list));
    if (!n || n>=sizeof(list)) return false;
    for (char* p=list;*p;) {
        char* end=nullptr;
        auto value=std::strtoul(p,&end,10);
        if (p==end || (*end && *end!=',')) break;
        if (value==number) return true;
        p=*end ? end+1 : end;
    }
    return false;
}

void save(unsigned number,const char* type,const void* data,size_t bytes) {
    char file[96]{};
    sprintf_s(file,"frame-%u.%s",number,type);
    FILE* output=nullptr;
    if (fopen_s(&output,file,"wbx")) winrt::throw_hresult(E_FAIL);
    auto written=std::fwrite(data,1,bytes,output);
    if (std::fclose(output)!=0 || written!=bytes) winrt::throw_hresult(E_FAIL);
}

NativeOptions config() {
    NativeOptions o;
    o.namedGBuffer=true;
    o.cameraFallback=false;
    o.publishFrames=false;
    return o;
}
struct Replay {
    NativeLayer layer{config()};
    NativeHookScope callbacks{layer};
    Staging depth,motion;
    unsigned count=0;

    Stats measure(native_detail::Capture& pass, const Frame& f) {
        using DirectX::PackedVector::XMConvertHalfToFloat;
        auto* ctx=layer.context();
        auto vp=pass.namedViewport;
        if (vp.TopLeftX!=0 || vp.TopLeftY!=0 || !(vp.Width>=1 && vp.Width<=f.info.width) ||
            !(vp.Height>=1 && vp.Height<=f.info.height)) winrt::throw_hresult(E_INVALIDARG);
        depth.copy(ctx,f.depth,DXGI_FORMAT_R24G8_TYPELESS);
        motion.copy(ctx,f.motion,DXGI_FORMAT_R16G16_FLOAT);
        Read z(ctx,depth),v(ctx,motion);
        Stats s;
        s.w=UINT(vp.Width); s.h=UINT(vp.Height);
        const bool dump=selected(count+1);
        std::vector<float> zfile;
        std::vector<uint16_t> mvfile;
        if (dump) {zfile.reserve(s.w*s.h);mvfile.reserve(s.w*s.h*2);}
        for (UINT y=0;y<s.h;++y) {
            auto d=reinterpret_cast<const uint32_t*>(z.row(y));
            auto mv=reinterpret_cast<const uint16_t*>(v.row(y));
            for (UINT x=0;x<s.w;++x) {
                float a=float(d[x]&0xffffff)/16777215.f;
                s.nearZ=std::min(s.nearZ,a);
                s.farZ=std::max(s.farZ,a);
                float u=XMConvertHalfToFloat(mv[x*2]);
                float b=XMConvertHalfToFloat(mv[x*2+1]);
                if (dump) {
                    zfile.push_back(a);
                    mvfile.push_back(mv[x*2]); mvfile.push_back(mv[x*2+1]);
                }
                if (!std::isfinite(u) || !std::isfinite(b)) continue;
                ++s.finite;
                s.sumX+=u; s.sumY+=b;
                float length2=u*u+b*b;
                if (length2>0) ++s.nonzero;
                if (length2>1.e-4f) ++s.moving;
                if (length2>s.peak) { s.peak=length2; s.peakX=u; s.peakY=b; }
            }
        }
        if (dump) {
            save(count+1,"depth.f32",zfile.data(),zfile.size()*sizeof(float));
            save(count+1,"mv.rg16f",mvfile.data(),mvfile.size()*sizeof(uint16_t));
        }
        return s;
    }
    template<class Present>
    HRESULT present(IDXGISwapChain* swap,UINT flags,UINT call,Present next) {
        if ((flags&DXGI_PRESENT_TEST) || (layer.swapChain() && layer.swapChain()!=swap)) return next();
        auto state=layer.events(layer.context());
        Stats s;
        UINT slot=UINT(-1);
        HRESULT read=S_FALSE;
        if (state) {
            state->finishPass();
            if (auto frame=state->planes.frame(state->info.id);
                !state->invalid && state->namedSlot<D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT && frame) {
                slot=state->namedSlot;
                try {s=measure(*state,*frame);read=S_OK;}
                catch (...) {read=winrt::to_hresult();}
            }
        }
        auto hr=next(); // call the original Present exactly once
        if (hr!=S_OK) return hr;
        ++count;
        if (count==1) {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> immediate;
            if (SUCCEEDED(swap->GetDevice(IID_PPV_ARGS(&device)))) device->GetImmediateContext(&immediate);
            const bool same=device && immediate && layer.swapChain()==swap &&
                layer.device()==device.Get() && layer.context()==immediate.Get();
            printf("NATIVE_REPLAY first_present=%u original_replay_device_context=%u\n",call,UINT(same));
            if (!same) return hr;
            puts("NATIVE_CSV frame,call,slot,width,height,depth_min,depth_max,finite_mv,nonzero_mv,mv_gt_0.01,peak_raw_x,peak_raw_y,mean_x,mean_y");
        }
        if (read==S_OK) {
            const double divisor=s.finite ? double(s.finite) : 1.;
            printf("NATIVE_CSV %u,%u,%u,%u,%u,%.9g,%.9g,%u,%u,%u,%.9g,%.9g,%.9g,%.9g\n",
                count,call,slot,s.w,s.h,s.nearZ,s.farZ,s.finite,s.nonzero,s.moving,s.peakX,s.peakY,
                s.sumX/divisor,s.sumY/divisor);
        } else if (count<=4 || FAILED(read)) {
            printf("NATIVE_REPLAY frame=%u no_pair=0x%08x\n",count,unsigned(read));
        }
        return hr;
    }
};
Replay& current() {
    static thread_local Replay replay;
    return replay;
}
}

extern "C" HRESULT OfflinePresent(IDXGISwapChain* swap,UINT interval,UINT flags,UINT call) {
    auto& r=current();
    return r.present(swap,flags,call,[&]{return r.layer.present(swap,interval,flags);});
}
extern "C" HRESULT OfflinePresent1(IDXGISwapChain1* swap,UINT interval,UINT flags,
                                    const DXGI_PRESENT_PARAMETERS* p,UINT call) {
    auto& r=current();
    return r.present(swap,flags,call,[&]{return r.layer.present1(swap,interval,flags,p);});
}
