#include "NativeLayer.h"
#include "NativeScene.h"
using winrt::check_bool;
#include "IpcTest.h"
#include "../CameraTest.h"
#include "NativeHooks.h"
#include "CameraDepthPS.h"

extern "C" HRESULT NativeSdkPresent(IDXGISwapChain1*,UINT);
extern "C" void NativeSdkDraw(ID3D11DeviceContext*,ID3D11PixelShader*,ID3D11ShaderResourceView*);

namespace {
using dx11capture::NativeLayer;
using dx11capture::PlaneRole;
using dx11capture::tag;

struct Renderer {
    Gpu& gpu;
    Size size{320,192};
    com_ptr<IDXGISwapChain1> swap;
    com_ptr<ID3D11DepthStencilView> depth;
    com_ptr<ID3D11ShaderResourceView> depthInput;
    std::unique_ptr<CameraTest> camera;
    com_ptr<ID3D11DepthStencilState> writeDepth;
    com_ptr<ID3D11PixelShader> scene;
    Texture motion, decoy;
    std::unique_ptr<NativeLayer> layer;

    explicit Renderer(Gpu& g) : gpu(g) {
        auto device = gpu.device.get();
        com_ptr<IDXGIAdapter> adapter;
        check_hresult(gpu.dxgi->GetAdapter(adapter.put()));
        com_ptr<IDXGIFactory2> factory;
        check_hresult(adapter->GetParent(IID_PPV_ARGS(factory.put())));
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = size.w; d.Height = size.h;
        d.Format = bgra;
        d.BufferCount = 2;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.SampleDesc.Count = 1;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        check_hresult(factory->CreateSwapChainForComposition(device,&d,nullptr,swap.put()));
        check_hresult(device->CreatePixelShader(g_NativeScene,sizeof(g_NativeScene),nullptr,scene.put()));
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = TRUE;
        ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
        check_hresult(device->CreateDepthStencilState(&ds,writeDepth.put()));
        targets();
        attach(true);
    }

    void attach(bool normalized) {
        layer.reset();
        layer = std::make_unique<NativeLayer>(gpu.ctx.get(),swap.get(),
            dx11capture::NativeOptions{normalized,normalized});
        camera = std::make_unique<CameraTest>(layer->device());
        com_ptr<ID3D11DeviceContext> immediate;
        layer->device()->GetImmediateContext(immediate.put());
        require(immediate.get()==layer->context(),"Device returned the raw context");
        com_ptr<ID3D11DeviceChild> child;
        com_ptr<IDXGIObject> object;
        check_hresult(layer->context()->QueryInterface(IID_PPV_ARGS(child.put())));
        check_hresult(layer->swapChain()->QueryInterface(IID_PPV_ARGS(object.put())));
        require(child.get() == layer->context() && object.get() == layer->swapChain(),
                "COM parent interface bypassed decorator");
        com_ptr<IDXGISwapChain1> newer;
        require(layer->swapChain()->QueryInterface(IID_PPV_ARGS(newer.put())) == E_NOINTERFACE,
                "Unexpected raw swap-chain escape");
    }

    void targets(bool labelled = true) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width=size.w; d.Height=size.h;
        d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT_R32_TYPELESS;
        d.BindFlags=D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        com_ptr<ID3D11Texture2D> z;
        check_hresult(gpu.device->CreateTexture2D(&d,nullptr,z.put()));
        const char label[] = "_CameraDepthTexture";
        if (labelled) check_hresult(z->SetPrivateData(WKPDID_D3DDebugObjectName,sizeof(label)-1,label));
        depth = nullptr;
        D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
        ds.Format = DXGI_FORMAT_D32_FLOAT;
        ds.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        check_hresult(gpu.device->CreateDepthStencilView(z.get(),&ds,depth.put()));
        depthInput = nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        srv.Texture2D.MipLevels = 1;
        check_hresult(gpu.device->CreateShaderResourceView(z.get(),&srv,depthInput.put()));
        motion=gpu.make(size,DXGI_FORMAT_R16G16_FLOAT);
        decoy=gpu.make(size,DXGI_FORMAT_R16G16_FLOAT);
        if (labelled) check_hresult(tag(motion.rtv.get(),PlaneRole::CameraMotion));
    }

    void resize() {
        size.w=384;
        check_hresult(layer->swapChain()->ResizeBuffers(2,size.w,size.h,DXGI_FORMAT_UNKNOWN,0));
        targets(false);
    }

    void checkStartupFallback() {
        auto ctx = layer->context();
        auto chain = layer->swapChain();
        auto rt = motion.rtv.get();
        D3D11_VIEWPORT vp{0,0,float(size.w),float(size.h),0,1};
        ctx->RSSetViewports(1,&vp);
        ctx->PSSetShader(scene.get(),nullptr,0);
        D3D11_DEPTH_STENCIL_DESC z{};
        z.DepthEnable = TRUE;
        z.DepthFunc = D3D11_COMPARISON_ALWAYS;
        z.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        com_ptr<ID3D11DepthStencilState> readOnly;
        check_hresult(gpu.device->CreateDepthStencilState(&z,readOnly.put()));
        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED;
        com_ptr<ID3D11BlendState> masked;
        check_hresult(gpu.device->CreateBlendState(&blend,masked.put()));
        for (int i = 0; i < 4; ++i) {
            ID3D11RenderTargetView* rtvs[]{nullptr,nullptr,rt};
            ctx->OMSetRenderTargets(3,rtvs,depth.get());
            ctx->OMSetDepthStencilState(i == 1 ? readOnly.get() : writeDepth.get(),0);
            ctx->OMSetBlendState(i == 2 ? masked.get() : nullptr,nullptr,i == 3 ? 0u : ~0u);
            ctx->Draw(i == 0 ? 0 : 3,0);
            ctx->OMSetRenderTargets(0,nullptr,nullptr);
            require(chain->Present(0,0)==S_OK, "Active DXGI desktop session required");
            require(layer->status().result == S_FALSE && !layer->status().geometry,
                    "Empty draw or disabled writes incorrectly opened the bridge");
        }
        ctx->OMSetBlendState(nullptr,nullptr,~0u);
        for (int i = 0; i < 4; ++i) {
            camera->bind(ctx,true,depthInput.get(),i==0 ? nullptr : motion.srv.get(),decoy.srv.get());
            if (i==3) ctx->CSSetShader(nullptr,nullptr,0);
            else ctx->Dispatch(i==1 ? 0 : 1,1,1);
            camera->unbind(ctx);
            if (i==2) {
                camera->bind(ctx,false,depthInput.get(),decoy.srv.get(),motion.srv.get());
                ctx->Draw(3,0);
                camera->unbind(ctx);
            }
            require(chain->Present(0,0)==S_OK && layer->status().result==S_FALSE,
                    "Unexecuted, incomplete or conflicting camera inputs opened a stream");
        }
        dx11capture::ipc::Channel probe;
        require(!probe.open(GetCurrentProcessId(),false),"Unexpected stream on missing data");
        attach(true);
    }

    // The renderer only uses ordinary COM commands. It never calls the
    // snapshot, IPC or publisher APIs directly.
    void render(UINT i, bool burst = false) {
        auto ctx=layer->context();
        auto chain=layer->swapChain();
        com_ptr<ID3D11Texture2D> color;
        check_hresult(chain->GetBuffer(0,IID_PPV_ARGS(color.put())));
        com_ptr<ID3D11RenderTargetView> output;
        check_hresult(gpu.device->CreateRenderTargetView(color.get(),nullptr,output.put()));
        D3D11_VIEWPORT vp{0,0,float(size.w),float(size.h),0,1};
        ctx->RSSetViewports(1,&vp);
        ctx->OMSetDepthStencilState(writeDepth.get(),0);
        ctx->PSSetShader(scene.get(),nullptr,0);
        ID3D11RenderTargetView* rt[]{output.get(),decoy.rtv.get(),motion.rtv.get()};
        if (i == 4 && !burst) check_hresult(tag(motion.rtv.get(),PlaneRole::None));
        if (i == 10 && !burst) {
            check_hresult(tag(motion.rtv.get(),PlaneRole::None));
            const char name[] = "_CameraMotionVectorsTexture";
            check_hresult(motion.tex->SetPrivateData(WKPDID_D3DDebugObjectName,sizeof(name)-1,name));
        }
        if (i == 8 && !burst) check_hresult(tag(decoy.tex.get(),PlaneRole::CameraMotion));
        struct DrawValues { float dx,dy,z,offset,flat,padding[3]; };
        static_assert(sizeof(DrawValues) == sizeof(Gpu::Params));
        DrawValues p{};
        if (burst) {
            p.dx=(i&1) ? 1.f : -1.f;
            p.dy=(i&2) ? 2.f : -2.f;
            p.z=(i&4) ? .5f : .25f;
            p.flat=float(i)/255;
        } else {
            p.dx=((i&1) ? 32.f : -32.f)/size.w;
            p.z=i==3 ? .15f : .75f;
            p.offset=(i&1) ? 64.f : 96.f;
            p.flat=-1;
        }
        ctx->UpdateSubresource(gpu.params.get(),0,nullptr,&p,0,0);
        if (i==2 && !burst) {
            // Separate depth and MV passes, with a clear before the second.
            ctx->OMSetRenderTargets(1,rt,depth.get());
            ctx->Draw(3,0);
            ctx->ClearDepthStencilView(depth.get(),D3D11_CLEAR_DEPTH,0,0);
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(3,rt,nullptr,3,0,nullptr,nullptr);
            ctx->DrawInstanced(3,1,0,0);
        } else {
            ctx->OMSetRenderTargets(3,rt,depth.get());
            ctx->Draw(3,0);
        }
        if (!burst && i==5) {
            // Masked draws later in the pass must not hide earlier writes.
            ctx->OMSetBlendState(nullptr,nullptr,0);
            ctx->Draw(3,0);
            ctx->OMSetBlendState(nullptr,nullptr,~0u);
        }
        if (!burst && i==3) {
            auto before=layer->status();
            check_hresult(chain->Present(0,DXGI_PRESENT_TEST));
            require(before.frameId==layer->status().frameId,"Present test consumed geometry");
        }
        bool sampled = burst || i>=11;
        if (sampled) {
            ctx->OMSetRenderTargets(0,nullptr,nullptr);
            camera->bind(ctx,i%2==0,depthInput.get(),motion.srv.get(),decoy.srv.get());
            if (i%2==0) ctx->Dispatch(1,1,1);
            else ctx->Draw(3,0);
            camera->unbind(ctx);
        }
        if (burst || i!=6) {
            const float zero[4]{};
            ctx->ClearRenderTargetView(motion.rtv.get(),zero);
            ctx->OMSetRenderTargets(0,nullptr,nullptr);
            ctx->ClearDepthStencilView(depth.get(),D3D11_CLEAR_DEPTH,0,0);
        }
        auto hr=chain->Present(0,0);
        if (hr!=S_OK) fprintf(stderr,"Present frame %u: 0x%08x\n",i,unsigned(hr));
        require(hr==S_OK,"Composition Present failed");
        auto status=layer->status();
        check_hresult(status.result);
        if (status.result == S_OK) require(status.sampledInputs==sampled,"Incorrect camera source");
        if (!burst) {
            require(status.result==S_OK && status.geometry==(i!=4 && i!=8), "Wrong native capture status");
            if (i==4) check_hresult(tag(motion.rtv.get(),PlaneRole::CameraMotion));
            if (i==8) check_hresult(tag(decoy.tex.get(),PlaneRole::None));
        }
        ctx->OMSetRenderTargets(0,nullptr,nullptr);
    }
};

// Exercise SDK command hooks on the original objects, including shaders
// created before the swap chain reaches the first non-test Present.
void testPresentHook(Gpu& gpu) {
    Renderer host(gpu);
    host.layer.reset();
    host.camera.reset();
    host.targets(false);
    auto device=gpu.device.get();
    auto ctx=gpu.ctx.get();
    auto chain=host.swap.get();
    auto s=host.size;
    NativeLayer layer(dx11capture::NativeOptions{true,true,{-1,-1}});
    dx11capture::NativeHookScope hooks(layer);
    com_ptr<ID3D11PixelShader> depthPass;
    com_ptr<ID3D11ComputeShader> temporal;
    check_hresult(ID3D11Device_CreatePixelShader(device,g_CameraDepthPS,sizeof(g_CameraDepthPS),
                                                nullptr,depthPass.put()));
    check_hresult(ID3D11Device_CreateComputeShader(device,g_CameraCS,sizeof(g_CameraCS),nullptr,temporal.put()));
    check_hresult(NativeSdkPresent(chain,DXGI_PRESENT_TEST));
    require(!layer.device() && !layer.context(),"Test-only presentation attached a device");
    require(NativeSdkPresent(chain,0)==S_OK,"Bootstrap Present failed");
    require(layer.device()==device && layer.context()==ctx && layer.swapChain()==chain,
            "Present did not discover original device/context");
    Gpu reader;
    FrameReceiver receiver(GetCurrentProcessId());
    Pipeline pipe(reader,s,s,false,true,MotionBackend::Hlsl);
    D3D11_TEXTURE2D_DESC d{};
    d.Width=d.Height=d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
    d.Format=dx11capture::ipc::format;
    d.Usage=D3D11_USAGE_STAGING;
    d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    com_ptr<ID3D11Texture2D> sample;
    check_hresult(reader.device->CreateTexture2D(&d,nullptr,sample.put()));
    auto receive = [&](bool geometry) {
        std::optional<dx11capture::ipc::Notice> n;
        for (int i=0;i<30 && !n;++i) { n=receiver.receive(pipe); if (!n) Sleep(1); }
        require(n && n->id==layer.status().frameId && n->geometry==UINT(geometry),
                "Unexpected native shared notification");
    };
    auto pixel = [&](UINT x,UINT y,UINT mx,UINT my,UINT z) {
        D3D11_BOX box{x,y,0,x+1,y+1,1};
        reader.ctx->CopySubresourceRegion(sample.get(),0,0,0,0,pipe.geometry.tex.get(),0,&box);
        D3D11_MAPPED_SUBRESOURCE map{};
        check_hresult(reader.ctx->Map(sample.get(),0,D3D11_MAP_READ,0,&map));
        auto h=static_cast<const uint16_t*>(map.pData);
        // FP16 atlas stores the result of FP32 projection. Allow one
        // representable step on nonzero motion, but keep depth exact.
        auto close=[](UINT a,UINT b) {
            return b ? (a+1>=b && a<=b+1) : ((a&0x7fff)==0);
        };
        bool ok=close(h[0],mx) && close(h[1],my) && h[2]==z;
        if (!ok) fprintf(stderr,"Camera sample %04x %04x %04x, expected %04x %04x %04x\n",
                         unsigned(h[0]),unsigned(h[1]),unsigned(h[2]),mx,my,z);
        reader.ctx->Unmap(sample.get(),0);
        require(ok,"Wrong camera motion or depth");
    };

    struct View { float header[4],vp[16]; };
    View view{{1,2,3,4},{1,0,0,0, 0,1,0,0, 0,0,0,1, 0,0,1,0}};
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth=sizeof(View);
    bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    com_ptr<ID3D11Buffer> cb;
    check_hresult(device->CreateBuffer(&bd,nullptr,cb.put()));
    auto renderTarget=gpu.make(s);
    auto sink=renderTarget.rtv.get();
    com_ptr<ID3D11Resource> depthResource;
    com_ptr<ID3D11ShaderResourceView> otherDepth;
    D3D11_SHADER_RESOURCE_VIEW_DESC alternate{};
    host.depthInput->GetResource(depthResource.put());
    host.depthInput->GetDesc(&alternate);
    alternate.Texture2D.MipLevels=UINT(-1);
    check_hresult(device->CreateShaderResourceView(depthResource.get(),&alternate,otherDepth.put()));
    D3D11_VIEWPORT viewport{0,0,float(s.w),float(s.h),0,1};
    ID3D11DeviceContext_RSSetViewports(ctx,1,&viewport);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx,host.writeDepth.get(),0);
    auto render = [&](UINT i,float depth,bool realMV=false,bool omitCamera=false) {
        // Infinite reversed-Z projection, w=world.z. At device depth 0.5
        // one step corresponds to (-8,+4) pixels, at 0.25 to (-4,+2).
        view.vp[3]=i*32.f/s.w;
        view.vp[7]=i*16.f/s.h;
        ctx->UpdateSubresource(cb.get(),0,nullptr,&view,0,0);
        auto buffer=omitCamera ? nullptr : cb.get();
        ctx->PSSetConstantBuffers(3,1,&buffer);
        ID3D11DeviceContext_ClearDepthStencilView(ctx,host.depth.get(),D3D11_CLEAR_DEPTH,depth,0);
        ID3D11DeviceContext_OMSetRenderTargets(ctx,1,&sink,nullptr);
        NativeSdkDraw(ctx,depthPass.get(),host.depthInput.get());
        // An unrelated depth-only pass must not hide the real pair below.
        if (realMV) NativeSdkDraw(ctx,depthPass.get(),otherDepth.get());
        ID3D11DeviceContext_OMSetRenderTargets(ctx,0,nullptr,nullptr);
        if (realMV) {
            CameraTest pass(device);
            const float raw[]{-2.f/s.w,1.f/s.h,0,0};
            ctx->ClearRenderTargetView(host.motion.rtv.get(),raw);
            pass.bind(ctx,true,host.depthInput.get(),host.motion.srv.get(),host.decoy.srv.get());
            ID3D11DeviceContext_CSSetShader(ctx,temporal.get(),nullptr,0);
            ID3D11DeviceContext_Dispatch(ctx,1,1,1);
            pass.unbind(ctx);
            ID3D11DeviceContext_CSSetShader(ctx,nullptr,nullptr,0);
        }
        // Recycle both the matrix buffer and the depth surface before flip.
        View zero{};
        ctx->UpdateSubresource(cb.get(),0,nullptr,&zero,0,0);
        ID3D11DeviceContext_ClearDepthStencilView(ctx,host.depth.get(),D3D11_CLEAR_DEPTH,0,0);
        DXGI_PRESENT_PARAMETERS params{};
        require(IDXGISwapChain1_Present1(chain,0,0,&params)==S_OK,"Present1 failed");
        auto status=layer.status();
        require(status.depthAvailable && status.cameraAvailable!=omitCamera,"Camera or depth discovery failed");
        return status;
    };
    require(!render(0,.5f).geometry,"Camera history was not empty");
    require(render(1,.5f).cameraMotion,"Missing first reprojected frame");
    receive(true);
    pixel(160,96,0xc800,0x4400,0x3800);
    pixel(0,96,0,0,0xbc00); // reprojection left the screen
    require(render(2,.25f).cameraMotion,"Camera history lost");
    receive(true);
    pixel(160,96,0xc400,0x4000,0x3a00);
    require(pipe.geometryPair && pipe.interpolate()==MotionPath::Geometry,"Camera MV did not reach interpolator");
    auto mv=render(3,.5f,true);
    require(!mv.cameraMotion && mv.sampledInputs,"Real MV did not supersede camera motion");
    receive(true);
    pixel(160,96,0x4000,0xbc00,0x3800);
    require(!render(4,.5f,false,true).geometry,"Missing camera reused a stale matrix");
    receive(false);
    require(!render(5,.5f).geometry,"Matrix gap bridged");
    receive(false);
    layer.resetHistory();
    require(!render(6,.5f).geometry,"Camera cut reused history");
    check_hresult(IDXGISwapChain1_ResizeBuffers(chain,2,s.w,s.h,DXGI_FORMAT_UNKNOWN,0));
    require(!render(7,.5f).geometry,"Resize reused history");
    // No SRV sampling here. A unique camera DSV and a supplied matrix
    // should suffice. Equal matrices with jitter correction move by +1 px.
    auto manual = [&](float jitter) {
        require(layer.setCamera(view.vp,jitter,0),"Failed to submit camera");
        ID3D11DeviceContext_PSSetShader(ctx,host.scene.get(),nullptr,0);
        Gpu::Params values{0,0,.5f,0,.25f,0,0,0};
        ctx->UpdateSubresource(gpu.params.get(),0,nullptr,&values,0,0);
        ID3D11DeviceContext_OMSetRenderTargets(ctx,1,&sink,host.depth.get());
        ID3D11DeviceContext_Draw(ctx,3,0);
        ID3D11DeviceContext_OMSetRenderTargets(ctx,0,nullptr,nullptr);
        require(IDXGISwapChain1_Present(chain,0,0)==S_OK,"Camera DSV Present failed");
        return layer.status();
    };
    layer.resetHistory();
    require(!manual(0).geometry && manual(1).cameraMotion,"Anonymous DSV not found");
    receive(true);
    pixel(160,96,0x3c00,0,0x3800);
    layer.resetHistory();
    view={};
    require(!manual(0).geometry && manual(0).cameraMotion,"Singular VP test failed");
    receive(true);
    pixel(160,96,0,0,0xbc00);
    puts("PASS: raw DXGI Present/Present1, original device + context, reflected camera CB and depth SRV.");
    puts("PASS: camera (-8,+4) / (-4,+2), reversed Z, off-screen rejection, true MV priority, cuts, gap, resize, DSV, jitter and singular VP.");
}

int produce(Gpu& gpu,const char* token) {
    IpcSteps sync(winrt::to_hstring(token).c_str());
    auto wait=[&] { require(WaitForSingleObject(sync.advance.get(),10000)==WAIT_OBJECT_0,"Consumer stalled"); };
    auto done=[&] { check_bool(SetEvent(sync.done.get())); };
    {
        Renderer renderer(gpu);
        renderer.checkStartupFallback();
        for (UINT i=1;i<=12;++i) {
            wait();
            if (i==7) renderer.render(6); // one published frame skipped by the reader
            if (i==11) renderer.resize();
            renderer.render(i);
            done();
        }
        wait();
        renderer.attach(false);
        for (UINT k=1;k<=192;++k) {
            renderer.render(k,true);
            if (k%4==0) Sleep(2);
        }
        done();
        wait();
    }
    done();
    return 0;
}
} // namespace

int main(int argc,char** argv) {
    try {
        winrt::init_apartment();
        Gpu gpu;
        if (argc==3 && !strcmp(argv[1],"--test-publisher")) return produce(gpu,argv[2]);
        if (argc!=1) return 2;
        dx11capture::inputs::Profile profile;
        char id[33]{};
        for (int i=0;i<16;++i) sprintf_s(id+i*2,3,"%02x",unsigned(g_CameraPS[i+4]));
        require(profile.set(id,11,5) && profile.match(reinterpret_cast<const char*>(g_CameraPS),
                sizeof(g_CameraPS)).pair(),"Shader profile did not match");
        require(!profile.match(reinterpret_cast<const char*>(g_CameraCS),sizeof(g_CameraCS)).pair() &&
                !profile.set(id,11,11) && !profile.set(id,128,5) && !profile.set("bad",11,5),
                "Wrong shader ID or invalid slot accepted");
        puts("Native DX11 test: SDK command hooks + composition swap chain, no game or ReShade.");
        testPresentHook(gpu);
        testIpc(gpu);
        puts("PASS: startup fallback, depth/color write masks, sample masks, debug labels and explicit tags.");
        puts("PASS: anonymous depth + MV from PS/CS, decoy SRV, missing slot, zero work and camera conflict.");
        puts("PASS: native DX11 capture, split passes, early clears, test-only Present, ambiguous and missing MV.");
        return 0;
    } catch (const winrt::hresult_error& e) {
        fprintf(stderr,"DX11 HRESULT 0x%08x: %s\n",unsigned(e.code().value),winrt::to_string(e.message()).c_str());
    } catch (const std::exception& e) {
        fprintf(stderr,"DX11 test: %s\n",e.what());
    }
    return 1;
}
