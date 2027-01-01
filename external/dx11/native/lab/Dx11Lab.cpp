// Independent D3D11 composition renderer. No capture headers, import library,
// presentation callbacks, shader tags or shared-frame protocol.
#include <d3d11.h>
#include <dxgi1_2.h>
#include <winrt/base.h>
#include <array>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include "Triangle.h"
#include "NativeScene.h"
#include "CameraPS.h"
#include "CameraCS.h"
#include "CameraDepthPS.h"

using winrt::com_ptr;
using winrt::check_hresult;
static void require(bool b, const char* msg) { if (!b) throw std::runtime_error(msg); }
static constexpr UINT W=320, H=192;
static IDXGISwapChain1* primary;
// The optional lab tool can borrow the lab's own swap chain at a safe
// boundary. No callback is invoked by the render loop.
extern "C" __declspec(dllexport) IDXGISwapChain1* Dx11LabMainSurface() { return primary; }

struct Scene {
    com_ptr<ID3D11Device> dev;
    com_ptr<ID3D11DeviceContext> ctx;
    com_ptr<IDXGISwapChain1> swap;

    Scene() {
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
        check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,&level,1,D3D11_SDK_VERSION,dev.put(),nullptr,ctx.put()));
        com_ptr<IDXGIAdapter> adapter;
        check_hresult(dev.as<IDXGIDevice>()->GetAdapter(adapter.put()));
        DXGI_ADAPTER_DESC desc{};
        check_hresult(adapter->GetDesc(&desc));
        printf("Host GPU: %ls\n",desc.Description);
        com_ptr<IDXGIFactory2> factory;
        check_hresult(adapter->GetParent(IID_PPV_ARGS(factory.put())));
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width=W; d.Height=H; d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count=1; d.BufferCount=2;
        d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.Scaling=DXGI_SCALING_STRETCH; d.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
        check_hresult(factory->CreateSwapChainForComposition(dev.get(),&d,nullptr,swap.put()));
        primary=swap.get();
        printf("Host: chain=%p device=%p context=%p\n",swap.get(),dev.get(),ctx.get());
    }
    ~Scene() { primary=nullptr; }

    void flip() { require(swap->Present(0,0)==S_OK,"Present failed"); }

    // Produce real depth + velocity and another RG texture. Neither a
    // render target nor its sampled inputs are live at presentation.
    void render(UINT frames) {
        com_ptr<ID3D11VertexShader> vs;
        com_ptr<ID3D11PixelShader> scene,temporal,depthOnly;
        com_ptr<ID3D11ComputeShader> compute;
        check_hresult(dev->CreateVertexShader(g_Triangle,sizeof(g_Triangle),nullptr,vs.put()));
        check_hresult(dev->CreatePixelShader(g_NativeScene,sizeof(g_NativeScene),nullptr,scene.put()));
        check_hresult(dev->CreatePixelShader(g_CameraPS,sizeof(g_CameraPS),nullptr,temporal.put()));
        check_hresult(dev->CreateComputeShader(g_CameraCS,sizeof(g_CameraCS),nullptr,compute.put()));
        check_hresult(dev->CreatePixelShader(g_CameraDepthPS,sizeof(g_CameraDepthPS),nullptr,depthOnly.put()));
        auto texture=[&](DXGI_FORMAT format,UINT bind) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width=W; d.Height=H; d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
            d.Format=format; d.BindFlags=bind;
            com_ptr<ID3D11Texture2D> t;
            check_hresult(dev->CreateTexture2D(&d,nullptr,t.put()));
            return t;
        };
        auto sample=[&](ID3D11Texture2D* t, DXGI_FORMAT format) {
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format=format; desc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MipLevels=1;
            com_ptr<ID3D11ShaderResourceView> s;
            check_hresult(dev->CreateShaderResourceView(t,&desc,s.put()));
            return s;
        };
        auto target=[&](ID3D11Texture2D* tex) {
            com_ptr<ID3D11RenderTargetView> r;
            check_hresult(dev->CreateRenderTargetView(tex,nullptr,r.put()));
            return r;
        };
        com_ptr<ID3D11Texture2D> back;
        check_hresult(swap->GetBuffer(0,IID_PPV_ARGS(back.put())));
        auto color=target(back.get());
        auto z=texture(DXGI_FORMAT_R32_TYPELESS,D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE);
        auto depth=sample(z.get(),DXGI_FORMAT_R32_FLOAT);
        D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
        ds.Format=DXGI_FORMAT_D32_FLOAT; ds.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;
        com_ptr<ID3D11DepthStencilView> dsv;
        check_hresult(dev->CreateDepthStencilView(z.get(),&ds,dsv.put()));
        auto makeRG=[&]{return texture(DXGI_FORMAT_R16G16_FLOAT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);};
        auto a=makeRG(), b=makeRG();
        auto normals=target(a.get()), velocity=target(b.get());
        auto normalInput=sample(a.get(),DXGI_FORMAT_R16G16_FLOAT);
        auto velocityInput=sample(b.get(),DXGI_FORMAT_R16G16_FLOAT);
        auto temp=texture(DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_UNORDERED_ACCESS);
        auto output=target(temp.get());
        com_ptr<ID3D11UnorderedAccessView> uav;
        check_hresult(dev->CreateUnorderedAccessView(temp.get(),nullptr,uav.put()));
        auto constants=[&](UINT size) {
            D3D11_BUFFER_DESC d{}; d.ByteWidth=size; d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            com_ptr<ID3D11Buffer> result;
            check_hresult(dev->CreateBuffer(&d,nullptr,result.put()));
            return result;
        };
        auto values=constants(32), view=constants(80);
        D3D11_VIEWPORT vp{0,0,float(W),float(H),0,1};
        for (int mode=0;mode<4;++mode) {
            for (UINT i=0;i<frames;++i) {
                const float params[8]{(mode==1 ? -6.f : 8.f)/W,(mode==1 ? 3.f : -4.f)/H,
                    mode==0 ? .25f : mode==1 ? .75f : .5f,0,(mode+1)*.2f};
                ctx->UpdateSubresource(values.get(),0,nullptr,params,0,0);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(vs.get(),nullptr,0);
                ctx->PSSetShader(scene.get(),nullptr,0);
                auto cb=values.get();
                ctx->PSSetConstantBuffers(0,1,&cb);
                ctx->RSSetViewports(1,&vp);
                ctx->ClearDepthStencilView(dsv.get(),D3D11_CLEAR_DEPTH,1,0);
                ID3D11RenderTargetView* targets[]{color.get(),normals.get(),velocity.get()};
                ctx->OMSetRenderTargets(3,targets,dsv.get());
                ctx->Draw(3,0);
                ctx->OMSetRenderTargets(0,nullptr,nullptr);
                ID3D11ShaderResourceView* inputs[]{depth.get(),normalInput.get(),nullptr,nullptr,
                                                   nullptr,nullptr,mode<2 ? velocityInput.get() : nullptr};
                ID3D11ShaderResourceView* empty[7]{};
                if (mode==1) {
                    auto out=uav.get();
                    ctx->CSSetUnorderedAccessViews(0,1,&out,nullptr);
                    ctx->CSSetShaderResources(5,7,inputs);
                    ctx->CSSetShader(compute.get(),nullptr,0);
                    ctx->Dispatch(1,1,1);
                    ctx->CSSetShaderResources(5,7,empty);
                    out=nullptr;
                    ctx->CSSetUnorderedAccessViews(0,1,&out,nullptr);
                    ctx->CSSetShader(nullptr,nullptr,0);
                } else {
                    if (mode==3) {
                        float vpData[20]{1,2,3,4, 1,0,0,4.f*i/W, 0,1,0,2.f*i/H, 0,0,1,0, 0,0,0,1};
                        ctx->UpdateSubresource(view.get(),0,nullptr,vpData,0,0);
                        auto matrix=view.get();
                        ctx->PSSetConstantBuffers(3,1,&matrix);
                    }
                    auto out=output.get();
                    ctx->OMSetRenderTargets(1,&out,nullptr);
                    ctx->PSSetShaderResources(5,7,inputs);
                    ctx->PSSetShader(mode==3 ? depthOnly.get() : temporal.get(),nullptr,0);
                    ctx->Draw(3,0);
                    ctx->PSSetShaderResources(5,7,empty);
                    ctx->OMSetRenderTargets(0,nullptr,nullptr);
                }
                // Recycle both camera textures before any presentation.
                float zero[4]{};
                ctx->ClearRenderTargetView(velocity.get(),zero);
                ctx->ClearDepthStencilView(dsv.get(),D3D11_CLEAR_DEPTH,0,0);
                if (mode==1) {
                    DXGI_PRESENT_PARAMETERS p{};
                    require(swap->Present1(0,0,&p)==S_OK,"Present1 failed");
                } else flip();
                Sleep(10);
            }
        }
        ctx->ClearState();
    }
};

static void* dispatch(const void* obj) {
    void* p{}; std::memcpy(&p,obj,sizeof(p)); return p;
}

int main(int argc,char** argv) try {
    winrt::init_apartment();
    const bool observe=argc==2 && !strcmp(argv[1],"--observe");
    require(observe || argc==1,"Usage: Dx11Lab.exe [--observe]");
    Scene scene;
    auto chain=scene.swap.get();
    auto device=scene.dev.get();
    auto context=scene.ctx.get();
    auto tables=[&] {
        return std::array<void*,3>{dispatch(chain),dispatch(device),dispatch(context)};
    };
    const auto original=tables();
    scene.flip();
    scene.render(2);
    puts("Host: baseline direct COM rendering completed.");
    if (observe) {
        // Optional, explicit renderer tool. Only the test's own surface
        // is exported. Rendering contains no calls to the tool.
        wchar_t path[MAX_PATH]{};
        const auto n=GetModuleFileNameW(nullptr,path,MAX_PATH);
        require(n && n<MAX_PATH,"Lab path too long");
        auto file=std::filesystem::path(path).parent_path()/L"Dx11LabObserver.dll";
        auto dll=LoadLibraryExW(file.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        require(dll!=nullptr,"Missing lab observer");
        using Boundary=BOOL (*)();
        auto begin=reinterpret_cast<Boundary>(GetProcAddress(dll,"BeginLabObservation"));
        auto end=reinterpret_cast<Boundary>(GetProcAddress(dll,"EndLabObservation"));
        require(begin && end && begin(),"Observer start failed");
        auto staged=tables();
        require(staged[0]!=original[0] && staged[1]==original[1] && staged[2]==original[2],
                "Expected only the live swap chain to change on start");
        check_hresult(chain->Present(0,DXGI_PRESENT_TEST));
        require(tables()==staged,"DXGI_PRESENT_TEST changed device state");
        scene.flip();
        auto active=tables();
        require(active[0]==staged[0] && active[1]!=original[1] && active[2]!=original[2],
                "Expected live device and context observation after Present");
        puts("Host: live instance dispatch changed in two stages across first real Present.");
        scene.render(32);
        check_hresult(chain->ResizeBuffers(2,W,H,DXGI_FORMAT_UNKNOWN,0));
        scene.render(12);
        require(end() && tables()==original,"Observer did not restore original dispatch");
        require(FreeLibrary(dll) && !GetModuleHandleW(L"Dx11LabObserver.dll"),"Observer still loaded");
        scene.render(2);
        puts("Host: original dispatch restored, rendered again after DLL unload.");
    }
    require(!GetModuleHandleW(L"ReShade64.dll"),"Unexpected graphics runtime");
    puts("PASS: independent DX11 lab, direct COM calls, no ReShade.");
    return 0;
} catch (const winrt::hresult_error& e) {
    fprintf(stderr,"Lab HRESULT 0x%08x\n",unsigned(e.code().value)); return 1;
} catch (const std::exception& e) {
    fprintf(stderr,"Lab: %s\n",e.what()); return 1;
}
