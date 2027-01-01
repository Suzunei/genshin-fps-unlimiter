#pragma once
#include "CameraPS.h"
#include "CameraCS.h"

struct CameraTest {
    winrt::com_ptr<ID3D11PixelShader> ps;
    winrt::com_ptr<ID3D11ComputeShader> cs;
    winrt::com_ptr<ID3D11RenderTargetView> rtv;
    winrt::com_ptr<ID3D11UnorderedAccessView> uav;

    explicit CameraTest(ID3D11Device* device) {
        using winrt::check_hresult;
        check_hresult(device->CreatePixelShader(g_CameraPS,sizeof(g_CameraPS),nullptr,ps.put()));
        check_hresult(device->CreateComputeShader(g_CameraCS,sizeof(g_CameraCS),nullptr,cs.put()));
        D3D11_TEXTURE2D_DESC d{};
        d.Width=d.Height=d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
        d.BindFlags=D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
        winrt::com_ptr<ID3D11Texture2D> out;
        check_hresult(device->CreateTexture2D(&d,nullptr,out.put()));
        check_hresult(device->CreateRenderTargetView(out.get(),nullptr,rtv.put()));
        check_hresult(device->CreateUnorderedAccessView(out.get(),nullptr,uav.put()));
    }

    void bind(ID3D11DeviceContext* ctx, bool compute, ID3D11ShaderResourceView* depth,
              ID3D11ShaderResourceView* motion, ID3D11ShaderResourceView* decoy) {
        ID3D11ShaderResourceView* views[]{depth,decoy,nullptr,nullptr,nullptr,nullptr,motion};
        if (compute) {
            ctx->CSSetShader(cs.get(),nullptr,0);
            auto out = uav.get();
            ctx->CSSetUnorderedAccessViews(0,1,&out,nullptr);
            ctx->CSSetShaderResources(5,ARRAYSIZE(views),views);
        } else {
            auto out = rtv.get();
            ctx->OMSetRenderTargets(1,&out,nullptr);
            ctx->PSSetShaderResources(5,ARRAYSIZE(views),views);
            ctx->PSSetShader(ps.get(),nullptr,0);
        }
    }

    void unbind(ID3D11DeviceContext* ctx) {
        ID3D11ShaderResourceView* empty[7]{};
        ID3D11UnorderedAccessView* none{};
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
        ctx->CSSetUnorderedAccessViews(0,1,&none,nullptr);
        ctx->CSSetShaderResources(5,7,empty);
        ctx->PSSetShaderResources(5,7,empty);
        ctx->PSSetShader(nullptr,nullptr,0);
        ctx->CSSetShader(nullptr,nullptr,0);
    }
};
