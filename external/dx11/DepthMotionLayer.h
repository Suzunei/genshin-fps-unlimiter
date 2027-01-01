#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <utility>

namespace dx11capture {

// Pixel offset from the current sample to the previous frame, +Y down.
// Unjittered offset = raw RG * scale + bias. Set bias for jitter if needed.
struct MotionTransform {
    float scaleX = 1, scaleY = 1, biasX = 0, biasY = 0;
};

struct FrameInfo {
    std::uint64_t id;
    UINT width, height;
    bool reversedZ = false;
    MotionTransform motion{};
};

// Borrowed views on the producer's device. Consume on the same immediate
// context before the next capture/beginFrame. These are not shared handles.
struct Frame {
    FrameInfo info;
    ID3D11ShaderResourceView* depth;
    ID3D11ShaderResourceView* motion;
};

class DepthMotionLayer {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;

    struct Plane {
        Ptr<ID3D11Texture2D> texture;
        Ptr<ID3D11ShaderResourceView> srv;
        UINT width = 0, height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        bool captured = false;
    };

    Ptr<ID3D11DeviceContext> context;
    Ptr<ID3D11Device> device;
    FrameInfo info{};
    Plane depth, motion;
    bool active = false;

    HRESULT snapshot(Plane& plane, ID3D11View* view, UINT mip,
                     DXGI_FORMAT storage, DXGI_FORMAT sample) {
        Ptr<ID3D11Resource> resource;
        view->GetResource(resource.GetAddressOf());
        Ptr<ID3D11Texture2D> src;
        HRESULT hr = resource.As(&src);
        if (FAILED(hr)) return hr;
        D3D11_TEXTURE2D_DESC d{};
        src->GetDesc(&d);
        if (d.ArraySize != 1 || d.SampleDesc.Count != 1 || mip >= d.MipLevels)
            return DXGI_ERROR_UNSUPPORTED;
        UINT w = d.Width >> mip, h = d.Height >> mip;
        if ((w ? w : 1) != info.width || (h ? h : 1) != info.height)
            return E_INVALIDARG;

        if (plane.width != info.width || plane.height != info.height || plane.format != sample) {
            Plane next;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = next.width = info.width;
            desc.Height = next.height = info.height;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = storage;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            hr = device->CreateTexture2D(&desc, nullptr, next.texture.GetAddressOf());
            if (FAILED(hr)) return hr;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = next.format = sample;
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MipLevels = 1;
            hr = device->CreateShaderResourceView(next.texture.Get(), &sd, next.srv.GetAddressOf());
            if (FAILED(hr)) return hr;
            plane = std::move(next);
        }
        // Copy the entire selected subresource, including stencil if present.
        // The typed SRV exposes depth only. Never rebind the host's targets.
        context->CopySubresourceRegion(plane.texture.Get(), 0, 0, 0, 0, src.Get(), mip, nullptr);
        plane.captured = true;
        return S_OK;
    }

public:
    explicit DepthMotionLayer(ID3D11DeviceContext* immediate) : context(immediate) {
        if (context) context->GetDevice(device.GetAddressOf());
    }
    DepthMotionLayer(const DepthMotionLayer&) = delete;
    DepthMotionLayer& operator=(const DepthMotionLayer&) = delete;

    HRESULT beginFrame(FrameInfo next) {
        active = depth.captured = motion.captured = false;
        if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE ||
            device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return DXGI_ERROR_UNSUPPORTED;
        const auto& m = next.motion;
        if (!next.width || !next.height || !std::isfinite(m.scaleX) || !std::isfinite(m.scaleY) ||
            !std::isfinite(m.biasX) || !std::isfinite(m.biasY) || !m.scaleX || !m.scaleY)
            return E_INVALIDARG;
        info = next;
        active = true;
        return S_OK;
    }

    // Host calls after the last desired depth write, before unbind/clear.
    HRESULT captureDepth(std::uint64_t id) {
        if (!active || id != info.id) return E_INVALIDARG;
        depth.captured = false;
        Ptr<ID3D11DepthStencilView> view;
        context->OMGetRenderTargets(0, nullptr, view.GetAddressOf());
        if (!view) return DXGI_ERROR_NOT_FOUND;
        D3D11_DEPTH_STENCIL_VIEW_DESC d{};
        view->GetDesc(&d);
        if (d.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D) return DXGI_ERROR_UNSUPPORTED;
        auto copy = [&](DXGI_FORMAT storage, DXGI_FORMAT sample) {
            return snapshot(depth, view.Get(), d.Texture2D.MipSlice, storage, sample);
        };
        switch (d.Format) {
        case DXGI_FORMAT_D16_UNORM:
            return copy(DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM);
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
            return copy(DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
        case DXGI_FORMAT_D32_FLOAT:
            return copy(DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT);
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            return copy(DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
        default: return DXGI_ERROR_UNSUPPORTED;
        }
    }

    // The host identifies the velocity pass and MRT slot. The format alone
    // cannot distinguish a motion field from normals or another G-buffer.
    HRESULT captureMotion(std::uint64_t id, UINT slot) {
        if (!active || id != info.id) return E_INVALIDARG;
        motion.captured = false;
        if (slot >= D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) return E_INVALIDARG;
        ID3D11RenderTargetView* bound[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        context->OMGetRenderTargets(slot + 1, bound, nullptr);
        for (UINT i = 0; i < slot; ++i) if (bound[i]) bound[i]->Release();
        Ptr<ID3D11RenderTargetView> view;
        view.Attach(bound[slot]);
        if (!view) return DXGI_ERROR_NOT_FOUND;
        D3D11_RENDER_TARGET_VIEW_DESC d{};
        view->GetDesc(&d);
        if (d.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D) return DXGI_ERROR_UNSUPPORTED;
        switch (d.Format) {
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R16G16_UNORM:
            return snapshot(motion, view.Get(), d.Texture2D.MipSlice, d.Format, d.Format);
        default: return DXGI_ERROR_UNSUPPORTED;
        }
    }

    HRESULT captureDepthInput(std::uint64_t id, ID3D11ShaderResourceView* z) {
        if (!active || id != info.id) return E_INVALIDARG;
        depth.captured = motion.captured = false;
        if (!z) return DXGI_ERROR_NOT_FOUND;
        D3D11_SHADER_RESOURCE_VIEW_DESC zd{};
        z->GetDesc(&zd);
        if (zd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return DXGI_ERROR_UNSUPPORTED;
        Ptr<ID3D11Device> owner;
        z->GetDevice(&owner);
        if (owner.Get() != device.Get()) return E_INVALIDARG;
        DXGI_FORMAT storage;
        switch (zd.Format) {
        case DXGI_FORMAT_R16_UNORM: storage = DXGI_FORMAT_R16_TYPELESS; break;
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: storage = DXGI_FORMAT_R24G8_TYPELESS; break;
        case DXGI_FORMAT_R32_FLOAT: storage = DXGI_FORMAT_R32_TYPELESS; break;
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: storage = DXGI_FORMAT_R32G8X24_TYPELESS; break;
        default: return DXGI_ERROR_UNSUPPORTED;
        }
        return snapshot(depth, z, zd.Texture2D.MostDetailedMip, storage, zd.Format);
    }

    // A temporal pass may sample resolved, unnamed camera textures long
    // after the original DSV/RTV bindings have disappeared.
    HRESULT captureInputs(std::uint64_t id, ID3D11ShaderResourceView* z, ID3D11ShaderResourceView* mv) {
        if (!active || id != info.id) return E_INVALIDARG;
        depth.captured = motion.captured = false;
        if (!z || !mv) return DXGI_ERROR_NOT_FOUND;
        D3D11_SHADER_RESOURCE_VIEW_DESC md{};
        mv->GetDesc(&md);
        if (md.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return DXGI_ERROR_UNSUPPORTED;
        Ptr<ID3D11Device> owner;
        mv->GetDevice(&owner);
        if (owner.Get() != device.Get()) return E_INVALIDARG;
        if (md.Format != DXGI_FORMAT_R16G16_FLOAT && md.Format != DXGI_FORMAT_R32G32_FLOAT &&
            md.Format != DXGI_FORMAT_R16G16_SNORM && md.Format != DXGI_FORMAT_R16G16_UNORM)
            return DXGI_ERROR_UNSUPPORTED;
        HRESULT hr = captureDepthInput(id,z);
        if (FAILED(hr)) return hr;
        hr = snapshot(motion, mv, md.Texture2D.MostDetailedMip, md.Format, md.Format);
        if (FAILED(hr)) depth.captured = false;
        return hr;
    }

    ID3D11ShaderResourceView* depthView(std::uint64_t id) const {
        return active && id == info.id && depth.captured ? depth.srv.Get() : nullptr;
    }

    [[nodiscard]] std::optional<Frame> frame(std::uint64_t id) const {
        if (!active || id != info.id || !depth.captured || !motion.captured) return std::nullopt;
        return Frame{info, depth.srv.Get(), motion.srv.Get()};
    }
};

} // namespace dx11capture
