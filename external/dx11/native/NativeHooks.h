#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>

// Include after the SDK in renderer translation units using COBJMACROS.
// Only the listed calls are instrumented. The SDK headers on disk and
// all COM vtables remain unchanged. Render-thread registration is scoped.
#ifdef __cplusplus
namespace dx11capture {
class NativeLayer;
class NativeHookScope {
    NativeLayer* previous;
public:
    explicit NativeHookScope(NativeLayer& layer) noexcept;
    ~NativeHookScope();
    NativeHookScope(const NativeHookScope&)=delete;
    NativeHookScope& operator=(const NativeHookScope&)=delete;
};
}
extern "C" {
#endif
#include "NativeCommands.h"
HRESULT STDMETHODCALLTYPE FrameBridge_Present1(IDXGISwapChain1*,UINT,UINT,const DXGI_PRESENT_PARAMETERS*);
#undef IDXGISwapChain1_Present1
#define IDXGISwapChain1_Present1 FrameBridge_Present1
#undef IDXGISwapChain1_Present
#define IDXGISwapChain1_Present(s,i,f) FrameBridge_Present((IDXGISwapChain*)(s),(i),(f))
#undef IDXGISwapChain1_ResizeBuffers
#define IDXGISwapChain1_ResizeBuffers(s,n,w,h,fmt,f) FrameBridge_ResizeBuffers((IDXGISwapChain*)(s),(n),(w),(h),(fmt),(f))
#ifdef __cplusplus
}
#endif
