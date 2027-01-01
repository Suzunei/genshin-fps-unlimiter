#include "DepthMotionLayer.h"
#include <dxgi1_6.h>
#include <d3d11sdklayers.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>
#include "Triangle.h"
#include "ScenePS.h"
#include "InspectPS.h"

using Microsoft::WRL::ComPtr;
using namespace dx11capture;

static void check(HRESULT hr) {
    if (FAILED(hr)) {
        std::fprintf(stderr, "HRESULT 0x%08x\n", unsigned(hr));
        throw std::runtime_error("Direct3D call failed");
    }
}
static void expect(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct TestHost {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11InfoQueue> debug;
    ComPtr<ID3D11VertexShader> triangle;
    ComPtr<ID3D11PixelShader> scene, inspect;
    ComPtr<ID3D11Buffer> params;
    ComPtr<ID3D11DepthStencilState> writeDepth;
    struct Constants { MotionTransform motion; UINT reversedZ; float w, h; UINT packedUV; };
    static_assert(sizeof(Constants) == 32);

    explicit TestHost(bool warp) {
        ComPtr<IDXGIFactory6> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        ComPtr<IDXGIAdapter1> adapter;
        if (warp) check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        else check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                       IID_PPV_ARGS(&adapter)));
        DXGI_ADAPTER_DESC1 desc{};
        check(adapter->GetDesc1(&desc));
        std::printf("Adapter: %ls\n", desc.Description);
        auto create = [&](UINT flags) {
            D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
            return D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                &level, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx);
        };
        HRESULT hr = create(D3D11_CREATE_DEVICE_DEBUG);
        if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING) check(create(0));
        else {
            check(hr);
            check(device.As(&debug));
        }
        std::puts(debug ? "D3D11 validation on" : "D3D11 validation unavailable");
        check(device->CreateVertexShader(g_Triangle, sizeof(g_Triangle), nullptr, &triangle));
        check(device->CreatePixelShader(g_ScenePS, sizeof(g_ScenePS), nullptr, &scene));
        check(device->CreatePixelShader(g_InspectPS, sizeof(g_InspectPS), nullptr, &inspect));
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(Constants);
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check(device->CreateBuffer(&bd, nullptr, &params));
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = TRUE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
        check(device->CreateDepthStencilState(&ds, &writeDepth));
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(triangle.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, params.GetAddressOf());
    }

    ComPtr<ID3D11Texture2D> texture(UINT w, UINT h, DXGI_FORMAT fmt, UINT flags, UINT samples = 1, UINT levels = 1) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h;
        d.MipLevels = levels;
        d.ArraySize = 1;
        d.SampleDesc.Count = samples;
        d.Format = fmt;
        d.BindFlags = flags;
        if (!flags) {
            d.Usage = D3D11_USAGE_STAGING;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        }
        ComPtr<ID3D11Texture2D> t;
        check(device->CreateTexture2D(&d, nullptr, &t));
        return t;
    }

    ComPtr<ID3D11RenderTargetView> rtv(UINT w, UINT h, DXGI_FORMAT fmt) {
        auto t = texture(w, h, fmt, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        ComPtr<ID3D11RenderTargetView> v;
        check(device->CreateRenderTargetView(t.Get(), nullptr, &v));
        return v;
    }

    void verify(const Frame& frame, const FrameInfo& expected, bool packed) {
        UINT w = expected.width, h = expected.height;
        expect(frame.info.width == w && frame.info.height == h && frame.info.id == expected.id,
               "Frame metadata mismatch");
        auto& m = frame.info;
        Constants c{m.motion, UINT(m.reversedZ), float(w), float(h), 0};
        ctx->UpdateSubresource(params.Get(), 0, nullptr, &c, 0, 0);
        auto result = rtv(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT);
        ctx->OMSetRenderTargets(1, result.GetAddressOf(), nullptr);
        ID3D11ShaderResourceView* inputs[] = {frame.depth, frame.motion};
        ctx->PSSetShaderResources(0, 2, inputs);
        ctx->PSSetShader(inspect.Get(), nullptr, 0);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* empty[2]{};
        ctx->PSSetShaderResources(0, 2, empty);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        auto readback = texture(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, 0);
        ComPtr<ID3D11Resource> output;
        result->GetResource(&output);
        ctx->CopyResource(readback.Get(), output.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        check(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &map));
        UINT errors = 0;
        float jitterX = expected.motion.biasX - (packed ? w * .5f : 0);
        float jitterY = expected.motion.biasY - (packed ? h * .5f : 0);
        for (UINT y = 0; y < h; ++y) {
            auto row = reinterpret_cast<const float*>(static_cast<BYTE*>(map.pData) + y * map.RowPitch);
            for (UINT x = 0; x < w; ++x) {
                auto p = row + 4 * x;
                bool obj = x >= w/4 && x < 3*w/4 && y >= h/4 && y < 3*h/4;
                if (!(std::abs(p[0] - (obj ? .25f : .875f)) < .00002f &&
                      std::abs(p[1] - (obj ? -8.f : 0.f) - jitterX) < .01f &&
                      std::abs(p[2] - (obj ? 4.f : 0.f) - jitterY) < .01f && p[3] == 1))
                    ++errors;
            }
        }
        ctx->Unmap(readback.Get(), 0);
        expect(!errors, "Depth or decoded motion mismatch");
    }

    void runCase(DepthMotionLayer& layer, FrameInfo info, DXGI_FORMAT depthFmt, DXGI_FORMAT mvFmt) {
        const auto id = info.id;
        const auto w = info.width, h = info.height;
        check(layer.beginFrame(info));
        expect(!layer.frame(id), "Previous data survived beginFrame");
        // Exercise a typeless, shader-readable resource with a nonzero mip.
        bool typeless = depthFmt == DXGI_FORMAT_R24G8_TYPELESS;
        auto z = typeless ? texture(w*2, h*2, depthFmt, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 1, 2)
                          : texture(w, h, depthFmt, D3D11_BIND_DEPTH_STENCIL);
        D3D11_DEPTH_STENCIL_VIEW_DESC vd{};
        vd.Format = typeless ? DXGI_FORMAT_D24_UNORM_S8_UINT : depthFmt;
        vd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MipSlice = typeless ? 1 : 0;
        ComPtr<ID3D11DepthStencilView> dsv;
        check(device->CreateDepthStencilView(z.Get(), &vd, &dsv));
        auto decoy = rtv(w, h, mvFmt), mv = rtv(w, h, mvFmt);
        ID3D11RenderTargetView* targets[] = {decoy.Get(), mv.Get()};
        ctx->OMSetRenderTargets(2, targets, dsv.Get());
        ctx->OMSetDepthStencilState(writeDepth.Get(), 0);
        bool packed = mvFmt == DXGI_FORMAT_R16G16_UNORM;
        Constants c{info.motion, UINT(info.reversedZ), float(w), float(h), UINT(packed)};
        ctx->UpdateSubresource(params.Get(), 0, nullptr, &c, 0, 0);
        D3D11_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
        ctx->RSSetViewports(1, &viewport);
        ctx->PSSetShader(scene.Get(), nullptr, 0);
        ctx->Draw(3, 0);
        check(layer.captureDepth(id));
        expect(!layer.frame(id), "Incomplete depth-only pair exposed");
        expect(layer.captureMotion(id - 1, 1) == E_INVALIDARG, "Stale frame accepted");
        expect(layer.captureMotion(id, 8) == E_INVALIDARG, "Invalid MRT slot accepted");
        check(layer.captureMotion(id, 1));
        expect(!layer.frame(id - 1) && layer.frame(id), "Frame pairing failed");
        ComPtr<ID3D11DepthStencilView> bound;
        ID3D11RenderTargetView* boundRT[2]{};
        ctx->OMGetRenderTargets(2, boundRT, &bound);
        bool untouched = bound.Get() == dsv.Get() && boundRT[0] == targets[0] && boundRT[1] == targets[1];
        for (auto v : boundRT) if (v) v->Release();
        expect(untouched, "Output bindings changed");

        // Capture again in a distinct motion pass with no DSV. Clearing
        // originals must not affect either snapshot.
        ctx->OMSetRenderTargets(2, targets, nullptr);
        check(layer.captureMotion(id, 1));
        DepthMotionLayer sampled(ctx.Get());
        if (typeless) {
            check(sampled.beginFrame(info));
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            desc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            desc.Texture2D.MostDetailedMip = 1;
            desc.Texture2D.MipLevels = 1;
            ComPtr<ID3D11ShaderResourceView> depthView, motionView;
            check(device->CreateShaderResourceView(z.Get(),&desc,&depthView));
            ComPtr<ID3D11Resource> resource;
            mv->GetResource(&resource);
            check(device->CreateShaderResourceView(resource.Get(),nullptr,&motionView));
            expect(sampled.captureInputs(id-1,depthView.Get(),motionView.Get())==E_INVALIDARG,
                   "Stale sampled pair accepted");
            expect(sampled.captureInputs(id,depthView.Get(),nullptr)==DXGI_ERROR_NOT_FOUND,
                   "Missing motion input accepted");
            expect(sampled.captureInputs(id,motionView.Get(),depthView.Get())==DXGI_ERROR_UNSUPPORTED,
                   "Swapped depth and motion inputs accepted");
            check(sampled.captureInputs(id,depthView.Get(),motionView.Get()));
        }
        const float zero[4]{};
        ctx->ClearRenderTargetView(mv.Get(), zero);
        ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0, 0);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        verify(layer.frame(id).value(), info, packed);
        if (typeless) {
            verify(sampled.frame(id).value(),info,packed);
            expect(FAILED(sampled.captureInputs(id,nullptr,nullptr)) && !sampled.frame(id),
                   "Failed input capture reused a stale pair");
            std::puts("PASS: sampled D24S8 mip 1 + packed RG16 motion, invalid and stale pairs withheld");
        }
        expect(layer.captureMotion(id, 1) == DXGI_ERROR_NOT_FOUND && !layer.frame(id),
               "Failed recapture left a stale motion field");
        std::printf("PASS: %ux%u depth=%u motion=%u reversed=%u, %u pixels\n",
                    w, h, unsigned(depthFmt), unsigned(mvFmt), unsigned(info.reversedZ), w*h);
    }

    void run() {
        DepthMotionLayer layer(ctx.Get());
        runCase(layer, {1, 128, 64, false, {-128, -64}}, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R16G16_FLOAT);
        runCase(layer, {2, 128, 64, true, {-128, -64, .25f, -.5f}}, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R16G16_FLOAT);
        runCase(layer, {3, 256, 128, true, {-256, -128}}, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32G32_FLOAT);
        runCase(layer, {4, 256, 128, false, {-256, -128}}, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16G16_SNORM);
        runCase(layer, {5, 128, 64, true, {-128, -64}}, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R16G16_FLOAT);

        runCase(layer, {6, 128, 64, false, {-128, -64, 64, 32}}, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R16G16_UNORM);

        check(layer.beginFrame({7, 128, 64}));
        expect(layer.captureDepth(7) == DXGI_ERROR_NOT_FOUND, "Missing DSV accepted");
        auto wrongSize = rtv(64, 64, DXGI_FORMAT_R16G16_FLOAT);
        ctx->OMSetRenderTargets(1, wrongSize.GetAddressOf(), nullptr);
        expect(layer.captureMotion(7, 0) == E_INVALIDARG && !layer.frame(7), "Wrong size accepted");
        auto color = rtv(128, 64, DXGI_FORMAT_R8G8B8A8_UNORM);
        ctx->OMSetRenderTargets(1, color.GetAddressOf(), nullptr);
        expect(layer.captureMotion(7, 0) == DXGI_ERROR_UNSUPPORTED, "Color accepted as motion");
        auto msaa = texture(128, 64, DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL, 4);
        ComPtr<ID3D11DepthStencilView> dsv;
        check(device->CreateDepthStencilView(msaa.Get(), nullptr, &dsv));
        ctx->OMSetRenderTargets(0, nullptr, dsv.Get());
        expect(layer.captureDepth(7) == DXGI_ERROR_UNSUPPORTED && !layer.frame(7), "MSAA accepted");
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        expect(layer.beginFrame({8, 0, 64}) == E_INVALIDARG && !layer.frame(7), "Bad dimensions accepted");
        ComPtr<ID3D11DeviceContext> deferred;
        check(device->CreateDeferredContext(0, &deferred));
        expect(DepthMotionLayer(deferred.Get()).beginFrame({9, 128, 64}) == DXGI_ERROR_UNSUPPORTED,
               "Deferred context accepted");
        std::puts("PASS: incomplete, stale, invalid, unsupported inputs withheld");
        if (debug) {
            for (UINT64 i = 0; i < debug->GetNumStoredMessages(); ++i) {
                SIZE_T size = 0;
                check(debug->GetMessage(i, nullptr, &size));
                std::vector<BYTE> data(size);
                auto msg = reinterpret_cast<D3D11_MESSAGE*>(data.data());
                check(debug->GetMessage(i, msg, &size));
                if (msg->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
                    throw std::runtime_error(msg->pDescription);
            }
        }
    }
};

int main(int argc, char** argv) {
    try {
        bool warp = argc == 2 && std::strcmp(argv[1], "--warp") == 0;
        expect(argc == 1 || warp, "Expected no options or --warp");
        TestHost(warp).run();
        std::puts("PASS: D3D11 depth/motion capture");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
