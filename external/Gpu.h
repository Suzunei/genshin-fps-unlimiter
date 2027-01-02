#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <winrt/base.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <utility>
#include "Triangle.h"
#include "Copy.h"
#include "FindMotion.h"
#include "Midpoint.h"
#include "Upscale.h"
#include "ResolveArea.h"
#include "Sharpen.h"

using winrt::check_hresult;
using winrt::com_ptr;
constexpr auto bgra = DXGI_FORMAT_B8G8R8A8_UNORM;

struct Size {
    UINT w, h;
    bool operator==(const Size&) const = default;
};
struct Texture {
    com_ptr<ID3D11Texture2D> tex;
    com_ptr<ID3D11ShaderResourceView> srv;
    com_ptr<ID3D11RenderTargetView> rtv;
};
struct Gpu {
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> ctx;
    com_ptr<IDXGIDevice1> dxgi;
    com_ptr<ID3D11VertexShader> triangle;
    com_ptr<ID3D11PixelShader> copy, findMotion, midpoint, upscale, resolveArea, sharpen;
    com_ptr<ID3D11SamplerState> sampler;
    com_ptr<ID3D11Buffer> params;

    struct Params {
        float inW, inH, outW, outH, x, y, flowW, flowH;
        float phase = .5f, workW{}, workH{}, motionScale = 1.f;
    };
    static_assert(sizeof(Params) == 48);

    Gpu() {
        com_ptr<IDXGIFactory6> factory;
        check_hresult(CreateDXGIFactory1(IID_PPV_ARGS(factory.put())));
        com_ptr<IDXGIAdapter1> adapter;
        check_hresult(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                          IID_PPV_ARGS(adapter.put())));
        D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        check_hresult(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, device.put(), nullptr, ctx.put()));
        dxgi = device.as<IDXGIDevice1>();
        check_hresult(dxgi->SetMaximumFrameLatency(1));
        DXGI_ADAPTER_DESC1 desc{};
        check_hresult(adapter->GetDesc1(&desc));
        printf("GPU: %ls\n", desc.Description);

        check_hresult(device->CreateVertexShader(g_Triangle, sizeof(g_Triangle), nullptr, triangle.put()));
        auto pixel = [&](auto& code, auto& out) {
            check_hresult(device->CreatePixelShader(code, sizeof(code), nullptr, out.put()));
        };
        pixel(g_Copy, copy);
        pixel(g_FindMotion, findMotion);
        pixel(g_Midpoint, midpoint);
        pixel(g_Upscale, upscale);
        pixel(g_ResolveArea, resolveArea);
        pixel(g_Sharpen, sharpen);
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        check_hresult(device->CreateSamplerState(&sd, sampler.put()));
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(Params);
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check_hresult(device->CreateBuffer(&bd, nullptr, params.put()));
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(triangle.get(), nullptr, 0);
        auto s = sampler.get();
        ctx->PSSetSamplers(0, 1, &s);
        auto b = params.get();
        ctx->PSSetConstantBuffers(0, 1, &b);
    }

    Texture make(Size s, DXGI_FORMAT format = bgra, bool pyramid = false) {
        Texture t;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = s.w; d.Height = s.h; d.MipLevels = pyramid ? 4 : 1;
        d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = format;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (pyramid) d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        check_hresult(device->CreateTexture2D(&d, nullptr, t.tex.put()));
        check_hresult(device->CreateShaderResourceView(t.tex.get(), nullptr, t.srv.put()));
        check_hresult(device->CreateRenderTargetView(t.tex.get(), nullptr, t.rtv.put()));
        return t;
    }

    void draw(const com_ptr<ID3D11PixelShader>& ps, ID3D11RenderTargetView* target,
              Size size, const Texture& source, const Texture& prior = {}, const Texture& flow = {},
              const Texture& reverse = {}, float x = 0, float y = 0) {
        D3D11_VIEWPORT view{x, y, float(size.w), float(size.h), 0, 1};
        ctx->RSSetViewports(1, &view);
        ctx->OMSetRenderTargets(1, &target, nullptr);
        ID3D11ShaderResourceView* input[] = {source.srv.get(), prior.srv.get(), flow.srv.get(), reverse.srv.get()};
        ctx->PSSetShaderResources(0, 4, input);
        ctx->PSSetShader(ps.get(), nullptr, 0);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* empty[4]{};
        ctx->PSSetShaderResources(0, 4, empty);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }
};
