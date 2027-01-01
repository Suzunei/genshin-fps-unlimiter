#pragma once
#include "../DepthMotionLayer.h"
#include "../CameraInputs.h"
#include "../DeviceIdentity.h"
#include <cstring>

namespace dx11capture {

// Host-owned DX11 callbacks. Never identify velocity by the format alone.
// An explicit FPS_MV_PIXELS binding is already in previous-minus-current
// pixels. A named camera target needs UV conversion and a draw this frame.
class Dx11Hook {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11DeviceContext> context;
    Ptr<ID3D11Device> device;
    Ptr<ID3D11Texture2D> bound, written, snapshot;
    Ptr<ID3D11ShaderResourceView> copy;
    DXGI_FORMAT boundFormat = DXGI_FORMAT_UNKNOWN, copyFormat = DXGI_FORMAT_UNKNOWN;
    UINT copyWidth = 0, copyHeight = 0;
    bool drew = false, ambiguous = false;

    bool local(ID3D11DeviceChild* child) const {
        if (!child) return false;
        Ptr<ID3D11Device> owner;
        child->GetDevice(&owner);
        return sameDevice(device.Get(),owner.Get());
    }

    static bool cameraLabel(ID3D11DeviceChild* object) {
        char name[64]{};
        UINT size = sizeof(name) - 1;
        if (FAILED(object->GetPrivateData(WKPDID_D3DDebugObjectName, &size, name))) return false;
        return std::strcmp(name, "_CameraMotionVectorsTexture") == 0 ||
               std::strcmp(name, "CameraMotionVectorsTexture") == 0;
    }

    static bool motionFormat(DXGI_FORMAT f) {
        return f == DXGI_FORMAT_R16G16_FLOAT || f == DXGI_FORMAT_R32G32_FLOAT ||
               f == DXGI_FORMAT_R16G16_SNORM;
    }

    static bool depthFormat(DXGI_FORMAT f) {
        return f == DXGI_FORMAT_R16_UNORM || f == DXGI_FORMAT_R24_UNORM_X8_TYPELESS ||
               f == DXGI_FORMAT_R32_FLOAT || f == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    }

    bool compatible(ID3D11ShaderResourceView* view, UINT w, UINT h, bool isDepth) const {
        if (!local(view)) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        view->GetDesc(&v);
        if (v.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || v.Texture2D.MostDetailedMip ||
            !(isDepth ? depthFormat(v.Format) : motionFormat(v.Format))) return false;
        Ptr<ID3D11Resource> resource;
        Ptr<ID3D11Texture2D> texture;
        view->GetResource(&resource);
        if (FAILED(resource.As(&texture))) return false;
        D3D11_TEXTURE2D_DESC d{};
        texture->GetDesc(&d);
        return d.Width == w && d.Height == h && d.SampleDesc.Count == 1 && d.ArraySize == 1;
    }

    // Copy at a pass boundary before the host can repurpose the target.
    bool saveMotion(ID3D11Texture2D* source, DXGI_FORMAT format) {
        if (written && (written.Get() != source || copyFormat != format)) return false;
        D3D11_TEXTURE2D_DESC d{};
        source->GetDesc(&d);
        if (copyWidth != d.Width || copyHeight != d.Height || copyFormat != format) {
            D3D11_TEXTURE2D_DESC dst{};
            dst.Width = d.Width;
            dst.Height = d.Height;
            dst.MipLevels = dst.ArraySize = dst.SampleDesc.Count = 1;
            dst.Format = format;
            dst.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            Ptr<ID3D11Texture2D> next;
            Ptr<ID3D11ShaderResourceView> srv;
            if (FAILED(device->CreateTexture2D(&dst, nullptr, &next)) ||
                FAILED(device->CreateShaderResourceView(next.Get(), nullptr, &srv))) return false;
            snapshot = std::move(next);
            copy = std::move(srv);
            copyWidth = d.Width;
            copyHeight = d.Height;
            copyFormat = format;
        }
        context->CopySubresourceRegion(snapshot.Get(), 0, 0, 0, 0, source, 0, nullptr);
        written = source;
        return true;
    }

    void finishPass() {
        if (bound && drew && !ambiguous && !saveMotion(bound.Get(),boundFormat)) ambiguous = true;
        bound.Reset();
        drew = false;
    }

public:
    explicit Dx11Hook(ID3D11DeviceContext* ctx) : context(ctx) {
        if (ctx) ctx->GetDevice(&device);
    }
    Dx11Hook(const Dx11Hook&) = delete;
    Dx11Hook& operator=(const Dx11Hook&) = delete;

    void reset() {
        bound.Reset();
        written.Reset();
        ambiguous = drew = false;
    }

    void onTargets(UINT count, ID3D11RenderTargetView* const* views) {
        finishPass();
        if (!views || ambiguous || !context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
        for (UINT i = 0; i < count && i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
            auto view = views[i];
            if (!view) continue;
            D3D11_RENDER_TARGET_VIEW_DESC v{};
            view->GetDesc(&v);
            if (v.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || v.Texture2D.MipSlice ||
                !motionFormat(v.Format)) continue;
            Ptr<ID3D11Resource> resource;
            view->GetResource(&resource);
            if (!cameraLabel(resource.Get()) && !cameraLabel(view)) continue;
            Ptr<ID3D11Texture2D> tex;
            if (FAILED(resource.As(&tex)) || !local(tex.Get())) continue;
            D3D11_TEXTURE2D_DESC d{};
            tex->GetDesc(&d);
            if (d.ArraySize != 1 || d.SampleDesc.Count != 1) continue;
            if (bound && bound.Get() != tex.Get()) { ambiguous = true; return; }
            bound = std::move(tex);
            boundFormat = v.Format;
        }
    }

    void onDraw() { if (bound) drew = true; }

    // A PS or CS is about to consume the velocity field. Re-check the real
    // shader after state restores and read only the reflected motion slot.
    void onSample(bool compute) {
        if (ambiguous) return;
        auto slots = inputs::current(context.Get(),compute);
        auto view = inputs::resource(context.Get(),compute,slots.motion);
        if (!view || !local(view.Get())) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        view->GetDesc(&v);
        if (v.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || v.Texture2D.MostDetailedMip ||
            !motionFormat(v.Format)) return;
        Ptr<ID3D11Resource> resource;
        Ptr<ID3D11Texture2D> tex;
        view->GetResource(&resource);
        if (FAILED(resource.As(&tex))) return;
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        if (d.ArraySize != 1 || d.SampleDesc.Count != 1) return;
        if (written == tex && copyFormat == v.Format) return;
        if (!saveMotion(tex.Get(),v.Format)) ambiguous = true;
    }

    // The depth view must come from the host's public DEPTH binding.
    // A missing/disabled binding never causes a raw DSV lookup.
    // Returned SRVs are borrowed only until the next callback.
    std::optional<Frame> complete(std::uint64_t id, ID3D11Texture2D* color,
                                  ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* pixels,
                                  bool reversedZ, bool flipUvY = false) {
        finishPass();
        bool captured = written && !ambiguous;
        reset();
        if (!local(color) || !context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            return {};
        D3D11_TEXTURE2D_DESC d{};
        color->GetDesc(&d);
        if (d.SampleDesc.Count != 1 || d.ArraySize != 1 ||
            (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM && d.Format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
            !compatible(depth, d.Width, d.Height, true)) return {};
        FrameInfo info{id, d.Width, d.Height, reversedZ};
        if (pixels) {
            if (!compatible(pixels, d.Width, d.Height, false)) return {};
            return Frame{info, depth, pixels};
        }
        if (!captured || copyWidth != d.Width || copyHeight != d.Height) return {};
        info.motion = {-float(d.Width), flipUvY ? float(d.Height) : -float(d.Height)};
        return Frame{info, depth, copy.Get()};
    }
};
} // namespace dx11capture
