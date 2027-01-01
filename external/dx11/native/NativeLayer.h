#pragma once
#include "../FramePublisher.h"
#include "../CameraInputs.h"
#include "CameraMotion.h"
#include "NativeForwarders.h"
#include <dxgi1_2.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <utility>

namespace dx11capture {

// Native draw and presentation callbacks, serialized on the render thread.
enum class PlaneRole : UINT { None, CameraDepth, CameraMotion };
inline constexpr GUID roleKey{0x624232e7,0x23a9,0x4cb1,{0xa3,0x17,0x1e,0x8a,0xb1,0xb2,0x44,0xc8}};

inline HRESULT tag(ID3D11DeviceChild* resourceOrView, PlaneRole role) noexcept {
    if (!resourceOrView) return E_INVALIDARG;
    if (role == PlaneRole::None) return resourceOrView->SetPrivateData(roleKey, 0, nullptr);
    return resourceOrView->SetPrivateData(roleKey, sizeof(role), &role);
}

struct NativeOptions {
    bool reversedZ = false;
    // Scale first converts raw RG into previous-minus-current offsets.
    // In UV mode the result is then multiplied by the viewport size.
    bool uv = false;
    MotionTransform motion{}; // bias is always in pixels
    inputs::Profile profile{};
    bool cameraFallback = true;
    bool rowVectors = false; // mul(world, VP), independent of buffer packing
    bool namedGBuffer = false; // accept the paired Donut debug names on one OM pass
    bool publishFrames = true; // leave IPC disabled during offline diagnostics
};
struct PublishStatus {
    std::uint64_t frameId = 0;
    HRESULT result = S_FALSE;
    bool geometry = false;
    bool sampledInputs = false;
    bool cameraMotion = false;
    bool depthAvailable = false;
    bool cameraAvailable = false;
};

namespace native_detail {
using Microsoft::WRL::ComPtr;

inline PlaneRole roleOf(ID3D11DeviceChild* object) {
    PlaneRole role{};
    UINT bytes = sizeof(role);
    if (object->GetPrivateData(roleKey, &bytes, &role) == S_OK && bytes == sizeof(role)) return role;
    // Conventional, exact DX11 debug labels only. Format is not a semantic.
    char name[64]{};
    bytes = sizeof(name) - 1;
    if (object->GetPrivateData(WKPDID_D3DDebugObjectName, &bytes, name) != S_OK)
        return PlaneRole::None;
    const char* label = name[0] == '_' ? name + 1 : name;
    if (!std::strcmp(label, "CameraDepthTexture")) return PlaneRole::CameraDepth;
    if (!std::strcmp(label, "CameraMotionVectorsTexture")) return PlaneRole::CameraMotion;
    return PlaneRole::None;
}

inline bool matches(ID3D11View* view, PlaneRole expected) {
    auto role = roleOf(view);
    if (role != PlaneRole::None) return role == expected;
    ComPtr<ID3D11Resource> texture;
    view->GetResource(&texture);
    return roleOf(texture.Get()) == expected;
}

// A generic depth name alone cannot identify the main camera. Require a
// matching velocity target on the same draw pass, with unambiguous names.
inline bool textureNamed(ID3D11View* view,const char* expected) {
    if (!view) return false;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    char name[64]{};
    UINT n=sizeof(name)-1;
    if (resource->GetPrivateData(WKPDID_D3DDebugObjectName,&n,name)!=S_OK) return false;
    const auto len=std::strlen(expected);
    return (n==len || (n==len+1 && !name[len])) && !std::memcmp(name,expected,len);
}

struct Capture {
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Device> device;
    DepthMotionLayer planes, sampled, inferred;
    CameraMotion camera;
    CameraBinding vsCamera, psCamera, csCamera;
    ComPtr<ID3D11DepthStencilView> inferredDepth;
    bool depthConflict = false, cameraPass = false;
    ComPtr<ID3D11ShaderResourceView> sampledDepth, sampledMotion;
    inputs::Slots pixelSlots, computeSlots;
    bool conflict = false, sampledDepthConflict = false;
    NativeOptions options;
    FrameInfo info{};
    PublishStatus last{};
    std::unique_ptr<FramePublisher> publisher;
    ComPtr<ID3D11Texture2D> staged;
    ComPtr<ID3D11DepthStencilView> depth;
    ComPtr<ID3D11RenderTargetView> motion;
    D3D11_VIEWPORT namedViewport{};
    UINT namedSlot=D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
    bool drew = false, invalid = false;
    static constexpr UINT depthBit = 1u << D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
    UINT written = 0;
    ULONGLONG retryAfter = 0;

    Capture(ID3D11DeviceContext* ctx, IDXGISwapChain* chain, NativeOptions config)
        : context(ctx), planes(ctx), sampled(ctx), inferred(ctx), camera(ctx), options(config) {
        if (!ctx || !chain || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            winrt::throw_hresult(E_INVALIDARG);
        ctx->GetDevice(&device);
        ComPtr<ID3D11Device> other;
        winrt::check_hresult(chain->GetDevice(IID_PPV_ARGS(&other)));
        if (other.Get() != device.Get()) winrt::throw_hresult(E_INVALIDARG);
        configure(chain);
        refreshShaders();
    }

    void refreshShaders() {
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        ComPtr<ID3D11ComputeShader> cs;
        context->VSGetShader(&vs,nullptr,nullptr);
        context->PSGetShader(&ps,nullptr,nullptr);
        context->CSGetShader(&cs,nullptr,nullptr);
        vsCamera=cameraBinding(vs.Get());
        psCamera=cameraBinding(ps.Get());
        csCamera=cameraBinding(cs.Get());
        pixelSlots=inputs::lookup(ps.Get());
        computeSlots=inputs::lookup(cs.Get());
    }

    void releaseSources() {
        depth.Reset();
        motion.Reset();
        sampledDepth.Reset();
        sampledMotion.Reset();
        inferredDepth.Reset();
    }

    void begin(bool advance = true, bool presented = false) {
        drew = false;
        written = 0;
        releaseSources();
        camera.advance(presented);
        conflict = sampledDepthConflict = depthConflict = cameraPass = false;
        namedViewport={};
        namedSlot=D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
        if (advance || !info.id) ++info.id;
        invalid = FAILED(planes.beginFrame(info));
        sampled.beginFrame(info);
        inferred.beginFrame(info);
    }

    bool observeCamera(bool compute) {
        if (!options.cameraFallback || invalid) return false;
        if (camera.manual()) return camera.valid();
        bool bound = false;
        auto read = [&](CameraBinding b,auto get) {
            if (!b) return;
            ComPtr<ID3D11Buffer> cb;
            (context.Get()->*get)(b.slot,1,&cb);
            if (cb) {
                bound = true;
                camera.observe(cb.Get(),b,options.rowVectors);
            }
        };
        if (compute) read(csCamera,&ID3D11DeviceContext::CSGetConstantBuffers);
        else {
            read(vsCamera,&ID3D11DeviceContext::VSGetConstantBuffers);
            read(psCamera,&ID3D11DeviceContext::PSGetConstantBuffers);
        }
        return bound && camera.valid();
    }

    void consume(bool compute) {
        const auto& slots = compute ? computeSlots : pixelSlots;
        if (slots.depth>=inputs::missing || invalid || conflict || planes.frame(info.id)) return;
        auto z = inputs::resource(context.Get(), compute, slots.depth);
        if (!z) return;
        if (compute) observeCamera(true);
        auto mv = slots.pair() ? inputs::resource(context.Get(),compute,slots.motion) :
                                 ComPtr<ID3D11ShaderResourceView>{};
        if (sampledMotion) {
            // Only a competing pair can disqualify a complete temporal pass.
            conflict = mv && (z != sampledDepth || mv != sampledMotion);
            return;
        }
        if (!mv && sampledDepth) {
            sampledDepthConflict |= z != sampledDepth;
            return;
        }
        if (mv && SUCCEEDED(sampled.captureInputs(info.id, z.Get(), mv.Get()))) {
            sampledDepth = std::move(z);
            sampledMotion = std::move(mv);
            sampledDepthConflict = false;
        } else if (options.cameraFallback && SUCCEEDED(sampled.captureDepthInput(info.id,z.Get()))) {
            sampledDepthConflict |= sampledDepth && z != sampledDepth;
            sampledDepth=std::move(z);
        }
    }

    void onDraw() {
        drew = true;
        if ((vsCamera || psCamera || camera.manual()) && observeCamera(false)) cameraPass=true;
        consume(false);
    }

    void configure(IDXGISwapChain* chain) {
        staged.Reset();
        publisher.reset();
        retryAfter = 0;
        info.width = info.height = 0;
        ComPtr<ID3D11Texture2D> back;
        if (SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&back)))) {
            D3D11_TEXTURE2D_DESC d{};
            back->GetDesc(&d);
            if (d.SampleDesc.Count == 1 && d.ArraySize == 1 &&
                (d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_R8G8B8A8_UNORM)) {
                info.width = d.Width;
                info.height = d.Height;
            }
        }
        info.motion = options.motion;
        if (options.uv) {
            info.motion.scaleX *= info.width;
            info.motion.scaleY *= info.height;
        }
        info.reversedZ = options.reversedZ;
        begin(false); // resizing does not consume a displayed frame
    }

    // Several blend/depth states may be used on the same targets. Collect
    // potential writes per slot without copying a full texture per state.
    void collectWrites() {
        if (!std::exchange(drew,false) || invalid) return;
        ComPtr<ID3D11BlendState> blend;
        UINT samples = 0;
        context->OMGetBlendState(&blend,nullptr,&samples);
        if (!(samples & 1u)) return; // only single-sample surfaces qualify
        if (!(written & depthBit)) {
            ComPtr<ID3D11DepthStencilState> state;
            context->OMGetDepthStencilState(&state,nullptr);
            D3D11_DEPTH_STENCIL_DESC d{};
            if (state) state->GetDesc(&d);
            if (!state || (d.DepthEnable && d.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL))
                written |= depthBit;
        }
        if (!blend) {
            written |= depthBit - 1;
            return;
        }
        D3D11_BLEND_DESC d{};
        blend->GetDesc(&d);
        constexpr UINT rg = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
        for (UINT i=0; i<D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
            const auto& target = d.RenderTarget[d.IndependentBlendEnable ? i : 0];
            if ((target.RenderTargetWriteMask & rg)==rg) written |= 1u << i;
        }
    }

    // Snapshot the old targets before a binding change, clear or Present.
    void finishPass() {
        collectWrites();
        const auto writes = std::exchange(written,0u);
        const bool hasCamera = std::exchange(cameraPass,false);
        if (!writes || invalid) return;
        ID3D11RenderTargetView* targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        ComPtr<ID3D11DepthStencilView> dsv;
        context->OMGetRenderTargets(ARRAYSIZE(targets),targets,&dsv);
        UINT pairedSlot=ARRAYSIZE(targets);
        if ((writes & depthBit) && dsv) {
            D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
            dsv->GetDesc(&desc);
            if (!(desc.Flags & D3D11_DSV_READ_ONLY_DEPTH)) {
                if (options.namedGBuffer && textureNamed(dsv.Get(),"DepthBuffer")) {
                    for (UINT i=0;i<ARRAYSIZE(targets);++i) {
                        if (!(writes & (1u<<i)) || !textureNamed(targets[i],"MotionVectors")) continue;
                        if (pairedSlot!=ARRAYSIZE(targets)) { invalid=true; break; }
                        pairedSlot=i;
                    }
                    if (!invalid && pairedSlot!=ARRAYSIZE(targets)) {
                        UINT count=1;
                        context->RSGetViewports(&count,&namedViewport);
                        if (count!=1) namedViewport={};
                        namedSlot=pairedSlot;
                    }
                }
                if (pairedSlot!=ARRAYSIZE(targets) || matches(dsv.Get(),PlaneRole::CameraDepth)) {
                    if (depth && depth.Get()!=dsv.Get()) invalid = true;
                    depth = dsv;
                    if (FAILED(planes.captureDepth(info.id))) invalid = true;
                } else if (hasCamera && !depthConflict && !depth && !sampledDepth) {
                    // Accept a unique writable full-resolution camera DSV.
                    // A shadow map of the same size alone is not evidence.
                    D3D11_VIEWPORT viewport{};
                    UINT count=1;
                    context->RSGetViewports(&count,&viewport);
                    if (count==1 && viewport.TopLeftX==0 && viewport.TopLeftY==0 &&
                        viewport.Width==float(info.width) && viewport.Height==float(info.height) &&
                        viewport.MinDepth==0 && viewport.MaxDepth==1 &&
                        SUCCEEDED(inferred.captureDepth(info.id))) {
                        depthConflict = inferredDepth && inferredDepth!=dsv;
                        inferredDepth = dsv;
                    }
                }
            }
        }
        for (UINT i=0; i<ARRAYSIZE(targets); ++i) {
            ComPtr<ID3D11RenderTargetView> rtv;
            rtv.Attach(targets[i]); // OMGetRenderTargets adds a reference to each slot
            if (!rtv || invalid || !(writes & (1u << i))) continue;
            D3D11_RENDER_TARGET_VIEW_DESC desc{};
            rtv->GetDesc(&desc);
            if (desc.Format != DXGI_FORMAT_R16G16_FLOAT && desc.Format != DXGI_FORMAT_R32G32_FLOAT &&
                desc.Format != DXGI_FORMAT_R16G16_SNORM && desc.Format != DXGI_FORMAT_R16G16_UNORM)
                continue;
            if (i!=pairedSlot && !matches(rtv.Get(),PlaneRole::CameraMotion)) continue;
            if (motion && motion.Get()!=rtv.Get()) invalid = true;
            motion = rtv;
            if (FAILED(planes.captureMotion(info.id,i))) invalid = true;
        }
    }

    HRESULT stageColor(IDXGISwapChain* chain) {
        ComPtr<ID3D11Texture2D> back;
        auto hr = chain->GetBuffer(0, IID_PPV_ARGS(&back));
        if (FAILED(hr)) return hr;
        D3D11_TEXTURE2D_DESC d{};
        back->GetDesc(&d);
        if (d.Width != info.width || d.Height != info.height) return DXGI_ERROR_UNSUPPORTED;
        if (!staged) {
            d.MiscFlags = d.BindFlags = d.CPUAccessFlags = 0;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.MipLevels = 1;
            hr = device->CreateTexture2D(&d, nullptr, &staged);
            if (FAILED(hr)) return hr;
        }
        context->CopySubresourceRegion(staged.Get(),0,0,0,0,back.Get(),0,nullptr);
        return S_OK;
    }

    template<class Present>
    HRESULT present(IDXGISwapChain* chain, UINT flags, Present&& next) {
        if (flags & DXGI_PRESENT_TEST) return next();
        finishPass();
        auto frame = invalid ? std::optional<Frame>{} : planes.frame(info.id);
        last = {info.id,S_FALSE,false};
        // Prefer the host's explicit output tags. Never combine one tagged
        // output with one sampled input from an unrelated pass.
        const bool useInputs = !invalid && !frame && !conflict && sampledMotion;
        if (useInputs) frame = sampled.frame(info.id);
        auto z = planes.depthView(info.id);
        if (!z && !conflict && !sampledDepthConflict) z = sampled.depthView(info.id);
        if (!z && !depthConflict && !conflict) z = inferred.depthView(info.id);
        last.depthAvailable = !invalid && z;
        last.cameraAvailable = camera.valid();
        const bool useCamera = !invalid && !frame && z && options.cameraFallback && camera.pair();
        if (useCamera) frame = camera.reproject(info,z);
        // Snapshot before the flip and commit only after a successful Present.
        // Until both roles are known, leave the existing WGC source alone.
        if (options.publishFrames && (publisher || frame) && GetTickCount64() >= retryAfter)
            last.result = stageColor(chain);
        const HRESULT hr = next();
        if (hr != S_OK) {
            last.result = hr;
        } else if (last.result == S_OK) {
            try {
                if (!publisher) publisher = std::make_unique<FramePublisher>(context.Get());
                last.result = publisher->publish(info.id, staged.Get(), frame);
                last.geometry = last.result == S_OK && frame.has_value();
                last.sampledInputs = last.geometry && useInputs;
                last.cameraMotion = last.geometry && useCamera;
            } catch (...) {
                last.result = winrt::to_hresult();
            }
        }
        if (FAILED(last.result)) {
            publisher.reset();
            retryAfter = GetTickCount64()+500;
        }
        begin(true,hr==S_OK && !invalid && last.depthAvailable);
        return hr; // capture errors must never change the host's HRESULT
    }
};

// The wrapper owns its COM identity. Never hand out a raw interface in
// QueryInterface: that would allow calls to silently bypass the decorator.
template<class Derived, class Base, class Interface, class... Parents>
struct Proxy : Base {
    std::atomic<ULONG> refs{1};
    std::shared_ptr<Capture> state;
    Proxy(Interface* original, std::shared_ptr<Capture> s) : Base(original), state(std::move(s)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(Interface) &&
            ((iid != __uuidof(Parents)) && ...)) return E_NOINTERFACE;
        *result = static_cast<Interface*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --refs;
        if (!n) delete static_cast<Derived*>(this);
        return n;
    }
};

struct Context final : Proxy<Context,ContextBase,ID3D11DeviceContext,ID3D11DeviceChild> {
    using Proxy::Proxy;

    void STDMETHODCALLTYPE VSSetShader(ID3D11VertexShader* shader,
        ID3D11ClassInstance* const* classes, UINT count) override {
        target->VSSetShader(shader,classes,count);
        state->vsCamera=cameraBinding(shader);
    }
    void STDMETHODCALLTYPE PSSetShader(ID3D11PixelShader* shader,
        ID3D11ClassInstance* const* classes, UINT count) override {
        target->PSSetShader(shader,classes,count);
        state->pixelSlots = inputs::lookup(shader);
        state->psCamera=cameraBinding(shader);
    }
    void STDMETHODCALLTYPE CSSetShader(ID3D11ComputeShader* shader,
        ID3D11ClassInstance* const* classes, UINT count) override {
        target->CSSetShader(shader,classes,count);
        state->computeSlots = inputs::lookup(shader);
        state->csCamera=cameraBinding(shader);
    }
    void STDMETHODCALLTYPE Dispatch(UINT x, UINT y, UINT z) override {
        target->Dispatch(x,y,z);
        if (x && y && z) state->consume(true);
    }
    void STDMETHODCALLTYPE RSSetViewports(UINT count,const D3D11_VIEWPORT* viewports) override {
        if (state->cameraPass) state->finishPass();
        target->RSSetViewports(count,viewports);
    }

    void STDMETHODCALLTYPE OMSetRenderTargets(UINT n, ID3D11RenderTargetView* const* views,
                                               ID3D11DepthStencilView* dsv) override {
        state->finishPass();
        target->OMSetRenderTargets(n,views,dsv);
    }
    void STDMETHODCALLTYPE OMSetRenderTargetsAndUnorderedAccessViews(UINT n, ID3D11RenderTargetView* const* views,
        ID3D11DepthStencilView* dsv, UINT first, UINT count, ID3D11UnorderedAccessView* const* uavs,
        const UINT* initial) override {
        state->finishPass();
        target->OMSetRenderTargetsAndUnorderedAccessViews(n,views,dsv,first,count,uavs,initial);
    }
    void STDMETHODCALLTYPE OMSetDepthStencilState(ID3D11DepthStencilState* next, UINT ref) override {
        state->collectWrites();
        target->OMSetDepthStencilState(next,ref);
    }
    void STDMETHODCALLTYPE OMSetBlendState(ID3D11BlendState* next,const FLOAT factors[4],UINT mask) override {
        state->collectWrites();
        target->OMSetBlendState(next,factors,mask);
    }
    void STDMETHODCALLTYPE ClearDepthStencilView(ID3D11DepthStencilView* dsv,UINT flags,FLOAT z,UINT8 s) override {
        if (flags & D3D11_CLEAR_DEPTH) state->finishPass();
        target->ClearDepthStencilView(dsv,flags,z,s);
    }
    void STDMETHODCALLTYPE ClearRenderTargetView(ID3D11RenderTargetView* view,const FLOAT rgba[4]) override {
        state->finishPass();
        target->ClearRenderTargetView(view,rgba);
    }
    void STDMETHODCALLTYPE ClearState() override {
        state->finishPass();
        state->pixelSlots = state->computeSlots = {};
        state->vsCamera=state->psCamera=state->csCamera={};
        target->ClearState();
    }
    void STDMETHODCALLTYPE Draw(UINT n,UINT start) override {
        target->Draw(n,start);
        if (n) state->onDraw();
    }
    void STDMETHODCALLTYPE DrawIndexed(UINT n,UINT first,INT base) override {
        target->DrawIndexed(n,first,base);
        if (n) state->onDraw();
    }
    void STDMETHODCALLTYPE DrawInstanced(UINT n,UINT count,UINT first,UINT instance) override {
        target->DrawInstanced(n,count,first,instance);
        if (n && count) state->onDraw();
    }
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT n,UINT count,UINT first,INT base,UINT instance) override {
        target->DrawIndexedInstanced(n,count,first,base,instance);
        if (n && count) state->onDraw();
    }
    // Indirect argument buffers can describe zero work. Do not read
    // them back or treat those draws as evidence of a new camera frame.
    void STDMETHODCALLTYPE DrawAuto() override {
        state->invalid = true;
        target->DrawAuto();
    }
    void STDMETHODCALLTYPE DrawInstancedIndirect(ID3D11Buffer* args,UINT offset) override {
        state->invalid = true;
        target->DrawInstancedIndirect(args,offset);
    }
    void STDMETHODCALLTYPE DrawIndexedInstancedIndirect(ID3D11Buffer* args,UINT offset) override {
        state->invalid = true;
        target->DrawIndexedInstancedIndirect(args,offset);
    }
    void STDMETHODCALLTYPE ExecuteCommandList(ID3D11CommandList* list, BOOL restore) override {
        state->invalid = true; // opaque deferred work may have replaced either plane
        target->ExecuteCommandList(list,restore);
        if (!restore) state->refreshShaders();
    }
};

struct Device final : Proxy<Device,DeviceBase,ID3D11Device> {
    ComPtr<ID3D11DeviceContext> immediate;
    Device(ID3D11Device* device, std::shared_ptr<Capture> capture, ID3D11DeviceContext* ctx)
        : Proxy(device,std::move(capture)), immediate(ctx) {}
    void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext** out) override {
        if (out) immediate.CopyTo(out);
    }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const void* code, SIZE_T bytes,
        ID3D11ClassLinkage* linkage, ID3D11VertexShader** out) override {
        HRESULT hr=target->CreateVertexShader(code,bytes,linkage,out);
        if (hr==S_OK && out) inspectCamera(*out,code,bytes);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const void* code, SIZE_T bytes,
        ID3D11ClassLinkage* linkage, ID3D11PixelShader** out) override {
        HRESULT hr = target->CreatePixelShader(code,bytes,linkage,out);
        if (hr == S_OK && out) inputs::inspect(*out,code,bytes,state->options.profile);
        if (hr == S_OK && out) inspectCamera(*out,code,bytes);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateComputeShader(const void* code, SIZE_T bytes,
        ID3D11ClassLinkage* linkage, ID3D11ComputeShader** out) override {
        HRESULT hr = target->CreateComputeShader(code,bytes,linkage,out);
        if (hr == S_OK && out) inputs::inspect(*out,code,bytes,state->options.profile);
        if (hr == S_OK && out) inspectCamera(*out,code,bytes);
        return hr;
    }
};

struct Swap final : Proxy<Swap,SwapBase,IDXGISwapChain,IDXGIDeviceSubObject,IDXGIObject> {
    using Proxy::Proxy;
    HRESULT STDMETHODCALLTYPE Present(UINT sync,UINT flags) override {
        return state->present(target.Get(),flags,[&]{return target->Present(sync,flags);});
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count,UINT w,UINT h,DXGI_FORMAT f,UINT flags) override {
        state->releaseSources();
        auto hr = target->ResizeBuffers(count,w,h,f,flags);
        state->configure(target.Get());
        return hr;
    }
};
} // namespace native_detail

class NativeLayer {
    NativeOptions settings{};
    std::shared_ptr<native_detail::Capture> capture;
    Microsoft::WRL::ComPtr<IDXGISwapChain> primary;
    Microsoft::WRL::ComPtr<ID3D11Device> wrappedDevice;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> wrappedContext;
    Microsoft::WRL::ComPtr<IDXGISwapChain> wrappedSwap;
    PublishStatus bootstrap{};

    template<class Next>
    HRESULT presentImpl(IDXGISwapChain* chain,UINT flags,Next next) {
        if (!chain) return E_POINTER;
        if ((flags & DXGI_PRESENT_TEST) || (primary && chain!=primary.Get())) return next();
        if (!capture) {
            try {
                Microsoft::WRL::ComPtr<ID3D11Device> device;
                Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate;
                winrt::check_hresult(chain->GetDevice(IID_PPV_ARGS(&device)));
                device->GetImmediateContext(&immediate);
                capture=std::make_shared<native_detail::Capture>(immediate.Get(),chain,settings);
                primary=chain;
            } catch (...) {
                bootstrap.result=winrt::to_hresult();
                return next();
            }
        }
        return capture->present(chain,flags,next);
    }
public:
    // The native path needs only the first non-test presentation. It never
    // replaces the renderer's device, context, swap chain or COM identity.
    explicit NativeLayer(NativeOptions options = {}) : settings(options) {}

    HRESULT present(IDXGISwapChain* chain,UINT sync,UINT flags) {
        return presentImpl(chain,flags,[&]{ return chain->Present(sync,flags); });
    }
    HRESULT present1(IDXGISwapChain1* chain,UINT sync,UINT flags,const DXGI_PRESENT_PARAMETERS* params) {
        return presentImpl(chain,flags,[&]{ return chain->Present1(sync,flags,params); });
    }
    HRESULT resize(IDXGISwapChain* chain,UINT count,UINT w,UINT h,DXGI_FORMAT format,UINT flags) {
        if (!chain) return E_POINTER;
        const bool tracked = capture && chain==primary.Get();
        if (tracked) capture->releaseSources();
        HRESULT hr = chain->ResizeBuffers(count,w,h,format,flags);
        if (tracked) capture->configure(chain);
        return hr;
    }
    native_detail::Capture* events(ID3D11DeviceContext* ctx) const {
        return capture && capture->context.Get()==ctx ? capture.get() : nullptr;
    }
    void shaderCreated(ID3D11DeviceChild* shader,const void* code,SIZE_T bytes,bool vertex) const {
        if (!vertex) inputs::inspect(shader,code,bytes,settings.profile);
        if (settings.cameraFallback) native_detail::inspectCamera(shader,code,bytes);
    }
    bool setCamera(const float (&worldToClip)[16],float jitterX=0,float jitterY=0) {
        return capture && settings.cameraFallback && capture->camera.set(worldToClip,jitterX,jitterY);
    }

    // Backwards-compatible eager COM decorators for existing hosts.
    NativeLayer(ID3D11DeviceContext* context, IDXGISwapChain* swap, NativeOptions options = {})
        : settings(options),capture(std::make_shared<native_detail::Capture>(context,swap,options)),primary(swap) {
        wrappedContext.Attach(new native_detail::Context(context,capture));
        wrappedDevice.Attach(new native_detail::Device(capture->device.Get(),capture,wrappedContext.Get()));
        wrappedSwap.Attach(new native_detail::Swap(swap,capture));
    }
    ID3D11Device* device() const {
        return wrappedDevice ? wrappedDevice.Get() : capture ? capture->device.Get() : nullptr;
    }
    ID3D11DeviceContext* context() const {
        return wrappedContext ? wrappedContext.Get() : capture ? capture->context.Get() : nullptr;
    }
    IDXGISwapChain* swapChain() const { return wrappedSwap ? wrappedSwap.Get() : primary.Get(); }
    PublishStatus status() const { return capture ? capture->last : bootstrap; }
    void resetHistory() {
        if (!capture) return;
        capture->publisher.reset();
        capture->begin(false);
        capture->last={};
        capture->retryAfter=0;
    }
};
} // namespace dx11capture
