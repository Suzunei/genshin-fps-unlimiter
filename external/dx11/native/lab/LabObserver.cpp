// Optional diagnostics for the cooperating, single-threaded Dx11Lab only.
// The lab exposes its primary composition surface, never a device or context.
#include "../NativeLayer.h"
#include "../NativeHooks.h"
#include <dxgi1_6.h>
#include <d3d11_4.h>
#include <cstdio>
#include <optional>

namespace {
struct Session {
    dx11capture::NativeLayer layer{dx11capture::NativeOptions{false,true,{-1.f,-1.f}}};
    dx11capture::NativeHookScope callbacks{layer};
    winrt::com_ptr<IDXGISwapChain4> surface;
    winrt::com_ptr<ID3D11Device5> device;
    winrt::com_ptr<ID3D11DeviceContext4> context;
    DWORD thread = GetCurrentThreadId();
    bool tried=false;
    unsigned presented=0, extended=0, real=0, projected=0, color=0, errors=0;
};
std::optional<Session> session;
}

extern "C" bool labWatchSurface(IDXGISwapChain4*);
extern "C" void labWatchRendering(ID3D11Device5*,ID3D11DeviceContext4*);
extern "C" bool labRestore();

extern "C" __declspec(dllexport) BOOL BeginLabObservation() {
    if (session) return FALSE;
    using Surface=IDXGISwapChain1* (*)();
    auto surface=reinterpret_cast<Surface>(GetProcAddress(GetModuleHandleW(nullptr),"Dx11LabMainSurface"));
    if (!surface) return FALSE;
    auto& s=session.emplace();
    auto raw=surface();
    DXGI_SWAP_CHAIN_DESC1 d{};
    if (!raw || FAILED(raw->GetDesc1(&d)) || d.Width!=320 || d.Height!=192 || d.SwapEffect!=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL ||
        FAILED(raw->QueryInterface(IID_PPV_ARGS(s.surface.put()))) || s.surface.get()!=raw ||
        !labWatchSurface(s.surface.get())) {
        session.reset();
        return FALSE;
    }
    puts("Observer: active on the lab surface only. Waiting for Present.");
    return TRUE;
}

// Invoked after the real, non-test Present. NativeLayer discovers both
// objects from that Present; the plugin loader never supplies them.
extern "C" void labPresented(HRESULT hr, bool extended) {
    auto& s=*session;
    if (hr!=S_OK) { ++s.errors; return; }
    ++s.presented;
    if (extended) ++s.extended;
    if (!s.tried) {
        s.tried=true;
        auto dev=s.layer.device();
        auto ctx=s.layer.context();
        if (!dev || !ctx || s.layer.swapChain()!=s.surface.get() ||
            FAILED(dev->QueryInterface(IID_PPV_ARGS(s.device.put()))) || s.device.get()!=dev ||
            FAILED(ctx->QueryInterface(IID_PPV_ARGS(s.context.put()))) || s.context.get()!=ctx) {
            ++s.errors;
            puts("Observer: missing shared COM identities for SDK interfaces.");
            return;
        }
        printf("Present: chain=%p device=%p context=%p\n",s.layer.swapChain(),dev,ctx);
        labWatchRendering(s.device.get(),s.context.get());
        return;
    }
    const auto status=s.layer.status();
    if (FAILED(status.result)) {
        if (!s.errors) printf("Observer: publish failed 0x%08x\n",unsigned(status.result));
        ++s.errors;
    } else if (status.result==S_OK) {
        if (status.geometry && status.sampledInputs) ++s.real;
        else if (status.geometry && status.cameraMotion) ++s.projected;
        else if (!status.geometry) ++s.color;
    }
}

extern "C" __declspec(dllexport) BOOL EndLabObservation() {
    if (!session || session->thread!=GetCurrentThreadId() || !labRestore()) return FALSE;
    auto& s=*session;
    printf("Observer: presents=%u Present1=%u sampled=%u camera=%u color-only=%u errors=%u\n",
           s.presented,s.extended,s.real,s.projected,s.color,s.errors);
    session.reset();
    return TRUE;
}
