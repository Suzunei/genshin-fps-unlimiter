#include "NativeLayer.h"
#include "NativeHooks.h"

namespace dx11capture {
static thread_local NativeLayer* active = nullptr;
NativeHookScope::NativeHookScope(NativeLayer& layer) noexcept : previous(active) {
    active = &layer;
}
NativeHookScope::~NativeHookScope() { active = previous; }
}

using namespace dx11capture;
extern "C" {
#include "NativeCommands.inl"
HRESULT STDMETHODCALLTYPE FrameBridge_Present1(IDXGISwapChain1* chain,UINT sync,UINT flags,
                                               const DXGI_PRESENT_PARAMETERS* params) {
    if (active) return active->present1(chain,sync,flags,params);
    return chain->Present1(sync,flags,params);
}
}
