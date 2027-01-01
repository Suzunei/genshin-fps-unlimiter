// Only Dx11Lab's three live, owned COM instances are observed. All changes
// occur on its render thread at quiescent points. No executable code, shared
// system tables or other devices are modified. x64 Windows SDK ABI.
#define CINTERFACE
#define D3D11_NO_HELPERS
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include "../NativeHooks.h"

extern "C" void labPresented(HRESULT,bool);

namespace {
struct LabTables {
    IDXGISwapChain4* swap{};
    ID3D11Device5* device{};
    ID3D11DeviceContext4* immediate{};
    IDXGISwapChain4Vtbl* dxgi{};
    ID3D11Device5Vtbl* creation{};
    ID3D11DeviceContext4Vtbl* commands{};
    IDXGISwapChain4Vtbl display{};
    ID3D11Device5Vtbl shaders{};
    ID3D11DeviceContext4Vtbl draws{};
    DWORD owner{};
} lab;

// Restore the full vendor dispatch for the duration of each callback.
// The driver can re-enter its own private interfaces while executing a
// public method. Our SDK-sized copies only describe public methods.
// The lab serializes rendering and observer lifetime on one thread.
thread_local bool internal=false;
struct Observing {
    Observing() {
        internal=true;
        lab.swap->lpVtbl=lab.dxgi;
        if (lab.device) lab.device->lpVtbl=lab.creation;
        if (lab.immediate) lab.immediate->lpVtbl=lab.commands;
    }
    ~Observing() {
        lab.swap->lpVtbl=&lab.display;
        if (lab.device) lab.device->lpVtbl=&lab.shaders;
        if (lab.immediate) lab.immediate->lpVtbl=&lab.draws;
        internal=false;
    }
};
bool skip() { return internal || GetCurrentThreadId()!=lab.owner; }

HRESULT STDMETHODCALLTYPE present(IDXGISwapChain4* s,UINT sync,UINT flags) {
    if (skip()) return lab.dxgi->Present(s,sync,flags);
    Observing callback;
    if (flags & DXGI_PRESENT_TEST) return lab.dxgi->Present(s,sync,flags);
    auto hr=FrameBridge_Present(reinterpret_cast<IDXGISwapChain*>(s),sync,flags);
    labPresented(hr,false);
    return hr;
}
HRESULT STDMETHODCALLTYPE present1(IDXGISwapChain4* s,UINT sync,UINT flags,const DXGI_PRESENT_PARAMETERS* p) {
    if (skip()) return lab.dxgi->Present1(s,sync,flags,p);
    Observing callback;
    if (flags & DXGI_PRESENT_TEST) return lab.dxgi->Present1(s,sync,flags,p);
    auto hr=FrameBridge_Present1(reinterpret_cast<IDXGISwapChain1*>(s),sync,flags,p);
    labPresented(hr,true);
    return hr;
}
HRESULT STDMETHODCALLTYPE resize(IDXGISwapChain4* s,UINT count,UINT w,UINT h,DXGI_FORMAT fmt,UINT flags) {
    if (skip()) return lab.dxgi->ResizeBuffers(s,count,w,h,fmt,flags);
    Observing callback;
    return FrameBridge_ResizeBuffers(reinterpret_cast<IDXGISwapChain*>(s),count,w,h,fmt,flags);
}
}

extern "C" bool labWatchSurface(IDXGISwapChain4* surface) {
    if (lab.swap || !surface) return false;
    lab.owner=GetCurrentThreadId();
    lab.swap=surface;
    lab.dxgi=surface->lpVtbl;
    lab.display=*lab.dxgi;
    lab.display.Present=present;
    lab.display.Present1=present1;
    lab.display.ResizeBuffers=resize;
    surface->lpVtbl=&lab.display;
    return true;
}

extern "C" void labWatchRendering(ID3D11Device5* dev,ID3D11DeviceContext4* ctx) {
    lab.device=dev;
    lab.immediate=ctx;
    lab.creation=dev->lpVtbl;
    lab.commands=ctx->lpVtbl;
    lab.shaders=*lab.creation;
    lab.draws=*lab.commands;

#define LAB_SHADER(Method) \
    lab.shaders.Method=[](ID3D11Device5* d,auto... args)->HRESULT { \
        if (skip()) return lab.creation->Method(d,args...); \
        Observing callback; \
        return FrameBridge_##Method(reinterpret_cast<ID3D11Device*>(d),args...); \
    }
    LAB_SHADER(CreateVertexShader);
    LAB_SHADER(CreatePixelShader);
    LAB_SHADER(CreateComputeShader);
#undef LAB_SHADER

#define LAB_DRAW(Method) \
    lab.draws.Method=[](ID3D11DeviceContext4* c,auto... args)->void { \
        if (skip()) return lab.commands->Method(c,args...); \
        Observing callback; \
        FrameBridge_##Method(reinterpret_cast<ID3D11DeviceContext*>(c),args...); \
    }
    LAB_DRAW(VSSetShader);
    LAB_DRAW(PSSetShader);
    LAB_DRAW(CSSetShader);
    LAB_DRAW(Draw);
    LAB_DRAW(DrawIndexed);
    LAB_DRAW(DrawInstanced);
    LAB_DRAW(DrawIndexedInstanced);
    LAB_DRAW(DrawAuto);
    LAB_DRAW(DrawInstancedIndirect);
    LAB_DRAW(DrawIndexedInstancedIndirect);
    LAB_DRAW(Dispatch);
    LAB_DRAW(ClearState);
    LAB_DRAW(ExecuteCommandList);
    LAB_DRAW(OMSetRenderTargets);
    LAB_DRAW(OMSetRenderTargetsAndUnorderedAccessViews);
    LAB_DRAW(ClearDepthStencilView);
    LAB_DRAW(ClearRenderTargetView);
    LAB_DRAW(RSSetViewports);
    LAB_DRAW(OMSetDepthStencilState);
    LAB_DRAW(OMSetBlendState);
#undef LAB_DRAW
}

extern "C" bool labRestore() {
    if (!lab.swap || skip() || lab.swap->lpVtbl!=&lab.display ||
        (lab.device && lab.device->lpVtbl!=&lab.shaders) ||
        (lab.immediate && lab.immediate->lpVtbl!=&lab.draws)) return false;
    if (lab.immediate) lab.immediate->lpVtbl=lab.commands;
    if (lab.device) lab.device->lpVtbl=lab.creation;
    lab.swap->lpVtbl=lab.dxgi;
    lab={};
    return true;
}
