#pragma once
#include "DepthMotionLayer.h"
#include "DeviceIdentity.h"
#include "SharedFrames.h"
#include "PackVS.h"
#include "PackFrame.h"

namespace dx11capture {

// One publisher per cooperating process, on its rendering thread. It
// publishes a client-sized SDR image even when there is no geometry.
class FramePublisher {
    template<class T> using Ptr = winrt::com_ptr<T>;
    using Notice = ipc::Notice;
    struct Slot {
        Ptr<ID3D11RenderTargetView> output;
        Ptr<IDXGIKeyedMutex> mutex;
        winrt::handle handle;
    };
    struct Resources {
        Slot slots[2];
        Ptr<ID3D11Texture2D> color;
        Ptr<ID3D11ShaderResourceView> input;
        DXGI_FORMAT format{};
        Notice last{};
    } resources;
    struct Constants { MotionTransform transform; UINT height, reversedZ, valid, pad; };
    static_assert(sizeof(Constants) == 32);

    ipc::Channel channel;
    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext> immediate, recorder;
    Ptr<ID3D11VertexShader> vs;
    Ptr<ID3D11PixelShader> ps;
    Ptr<ID3D11Buffer> params;

    void allocate(const D3D11_TEXTURE2D_DESC& source) {
        using winrt::check_hresult;
        Resources next;
        auto& n = next.last;
        n.protocol = ipc::version;
        n.pid = GetCurrentProcessId();
        n.adapter = ipc::adapterId(device.get());
        check_hresult(CoCreateGuid(&n.stream));
        n.width = source.Width;
        n.height = source.Height;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = n.width;
        d.Height = n.height;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = next.format = source.Format;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        check_hresult(device->CreateTexture2D(&d, nullptr, next.color.put()));
        check_hresult(device->CreateShaderResourceView(next.color.get(), nullptr, next.input.put()));
        d.Height *= 2;
        d.Format = ipc::format;
        d.BindFlags |= D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        for (UINT i = 0; i < 2; ++i) {
            n.slot = i;
            auto& slot = next.slots[i];
            Ptr<ID3D11Texture2D> texture;
            check_hresult(device->CreateTexture2D(&d, nullptr, texture.put()));
            check_hresult(device->CreateRenderTargetView(texture.get(), nullptr, slot.output.put()));
            slot.mutex = texture.as<IDXGIKeyedMutex>();
            check_hresult(texture.as<IDXGIResource1>()->CreateSharedHandle(nullptr,
                DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                ipc::textureName(n).c_str(), slot.handle.put()));
        }
        resources = std::move(next);
    }

    bool local(ID3D11DeviceChild* child) const {
        if (!child) return false;
        Ptr<ID3D11Device> owner;
        child->GetDevice(owner.put());
        return sameDevice(device.get(),owner.get());
    }

public:
    explicit FramePublisher(ID3D11DeviceContext* context) {
        using winrt::check_hresult;
        if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            winrt::throw_hresult(E_INVALIDARG);
        immediate.copy_from(context);
        context->GetDevice(device.put());
        check_hresult(device->CreateDeferredContext(0, recorder.put()));
        check_hresult(device->CreateVertexShader(g_PackVS, sizeof(g_PackVS), nullptr, vs.put()));
        check_hresult(device->CreatePixelShader(g_PackFrame, sizeof(g_PackFrame), nullptr, ps.put()));
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = sizeof(Constants);
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check_hresult(device->CreateBuffer(&d, nullptr, params.put()));
        channel.open(GetCurrentProcessId(), true);
    }
    ~FramePublisher() { channel.write({}); }

    // S_FALSE means the slot or control block was busy. Skip it rather
    // than blocking the host. IDs count rendered frames, including skips.
    HRESULT publish(std::uint64_t id, ID3D11Texture2D* color,
                    const std::optional<Frame>& data = {}) noexcept {
        try {
            if (!local(color)) return E_INVALIDARG;
            D3D11_TEXTURE2D_DESC d{};
            color->GetDesc(&d);
            if (d.ArraySize != 1 || d.SampleDesc.Count != 1 ||
                (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM && d.Format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
                d.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION / 2)
                return DXGI_ERROR_UNSUPPORTED;
            auto& r = resources;
            if (!r.color || r.format != d.Format || d.Width != r.last.width || d.Height != r.last.height)
                allocate(d);
            if (r.last.stamp && id <= r.last.id) return E_INVALIDARG;
            auto n = r.last;
            n.slot ^= 1;
            n.id = id;
            n.stamp = ipc::now100ns();
            n.geometry = data && data->info.id == id && data->info.width == n.width &&
                data->info.height == n.height && local(data->depth) && local(data->motion);

            auto& slot = r.slots[n.slot];
            ipc::Access access(slot.mutex.get());
            if (!access) return S_FALSE;
            Constants c{{}, n.height, 0, n.geometry, 0};
            if (n.geometry) {
                c.transform = data->info.motion;
                c.reversedZ = data->info.reversedZ;
            }
            // Recording on a deferred context avoids clobbering any of the
            // application's output, shader, viewport or input bindings.
            auto ctx = recorder.get();
            ctx->CopySubresourceRegion(r.color.get(), 0, 0, 0, 0, color, 0, nullptr);
            ctx->UpdateSubresource(params.get(), 0, nullptr, &c, 0, 0);
            D3D11_VIEWPORT viewport{0, 0, float(n.width), float(n.height*2), 0, 1};
            ctx->RSSetViewports(1, &viewport);
            auto target = slot.output.get();
            ctx->OMSetRenderTargets(1, &target, nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vs.get(), nullptr, 0);
            ctx->PSSetShader(ps.get(), nullptr, 0);
            auto b = params.get();
            ctx->PSSetConstantBuffers(0, 1, &b);
            ID3D11ShaderResourceView* views[]{r.input.get(), n.geometry ? data->depth : nullptr,
                                             n.geometry ? data->motion : nullptr};
            ctx->PSSetShaderResources(0, 3, views);
            ctx->Draw(3, 0);
            Ptr<ID3D11CommandList> commands;
            winrt::check_hresult(ctx->FinishCommandList(FALSE, commands.put()));
            immediate->ExecuteCommandList(commands.get(), TRUE);
            access.release();
            if (!channel.write(n)) return S_FALSE;
            r.last = n;
            return S_OK;
        } catch (...) {
            auto hr = winrt::to_hresult();
            resources = {};
            return hr;
        }
    }
};
} // namespace dx11capture
