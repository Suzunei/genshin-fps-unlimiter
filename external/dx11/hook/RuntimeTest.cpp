// An independent D3D11 test application. This loads the official runtime
// explicitly for a swap chain created and owned entirely by this process.
#include <reshade.hpp>
#include "../SharedFrames.h"
#include "../DeviceIdentity.h"
#include <dxgi1_6.h>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <vector>
#include "Triangle.h"
#include "NativeScene.h"
#include "../CameraTest.h"

namespace fs = std::filesystem;
namespace api = reshade::api;
namespace ipc = dx11capture::ipc;
using winrt::com_ptr;
using winrt::check_hresult;
using winrt::check_bool;
constexpr UINT width = 384, height = 216;

static void require(bool ok, const char* error) {
    if (!ok) throw std::runtime_error(error);
}

struct Host {
    com_ptr<IDXGIAdapter1> adapter;
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> ctx;
    com_ptr<IDXGISwapChain1> swap;
    com_ptr<ID3D11Texture2D> color;
    com_ptr<ID3D11ShaderResourceView> depth, velocity;
    api::effect_runtime* runtime = nullptr;
    HWND hwnd{};
    HMODULE library{}, plugin{};
    using StopAddon = void (*)(HMODULE, HMODULE);
    StopAddon stopAddon{};

    void loadLibrary() {
        library = LoadLibraryExW(fs::absolute(L"ReShade64.dll").c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        check_bool(library != nullptr);
        require(GetProcAddress(library,"ReShadeCreateEffectRuntime") &&
                GetProcAddress(library,"ReShadeRegisterAddon"),"Incompatible ReShade runtime");
    }

    void open(bool automatic) {
        wchar_t exe[MAX_PATH]{};
        auto length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        require(length && length < MAX_PATH, "Cannot determine test directory");
        fs::current_path(fs::path(exe).parent_path());
        require(fs::is_regular_file(L"ReShade64.dll") && fs::is_regular_file(L"Bridge/FrameBridge.addon64") &&
                fs::is_regular_file(L"Effects/FrameBridge.fx"), "Runtime, add-on or effect missing");
        // Per-process flags for the SDK's explicit integration mode.
        if (!automatic) check_bool(SetEnvironmentVariableW(L"RESHADE_DISABLE_GRAPHICS_HOOK", L"1"));
        check_bool(SetEnvironmentVariableW(L"RESHADE_DISABLE_INPUT_HOOK", L"1"));
        RECT box{0,0,width,height};
        constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        check_bool(AdjustWindowRect(&box, style, FALSE));
        hwnd = CreateWindowExW(0,L"STATIC",L"FrameBridge | DX11 test", style, 50,50,
                               box.right-box.left,box.bottom-box.top,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        check_bool(hwnd != nullptr);
        if (automatic) loadLibrary();
        com_ptr<IDXGIFactory6> factory;
        check_hresult(CreateDXGIFactory1(IID_PPV_ARGS(factory.put())));
        check_hresult(factory->EnumAdapterByGpuPreference(0,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                         IID_PPV_ARGS(adapter.put())));
        DXGI_ADAPTER_DESC1 ad{};
        check_hresult(adapter->GetDesc1(&ad));
        printf("GPU: %ls\n",ad.Description);
        D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        check_hresult(D3D11CreateDevice(adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,&level,1,D3D11_SDK_VERSION,device.put(),nullptr,ctx.put()));
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width; desc.Height = height;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        check_hresult(factory->CreateSwapChainForHwnd(device.get(),hwnd,&desc,nullptr,nullptr,swap.put()));
        check_hresult(swap->GetBuffer(0,IID_PPV_ARGS(color.put())));
        if (automatic) {
            // In this path the runtime must discover the add-on itself.
            for (int i=0; i<35; ++i) tick();
            auto loaded = GetModuleHandleW(L"FrameBridge.addon64");
            wchar_t path[MAX_PATH]{};
            require(loaded && GetModuleFileNameW(loaded,path,MAX_PATH) &&
                    fs::equivalent(path,L"Bridge/FrameBridge.addon64"),
                    "ReShade did not auto-load this copy of FrameBridge");
            puts("PASS: ReShade automatically loaded Bridge/FrameBridge.addon64.");
            return;
        }
        loadLibrary();
        require(reshade::create_effect_runtime(api::device_api::d3d11,device.get(),ctx.get(),swap.get(),
                "ReShade.ini",&runtime) && runtime,"Runtime creation failed");
        // The SDK's explicit runtime does not perform the normal plug-in
        // directory scan. Register just our test add-on with the real API.
        if (!GetModuleHandleW(L"FrameBridge.addon64")) {
            plugin = LoadLibraryExW(fs::absolute(L"Bridge/FrameBridge.addon64").c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
            check_bool(plugin != nullptr);
            using InitAddon = bool (*)(HMODULE, HMODULE);
            auto init = reinterpret_cast<InitAddon>(GetProcAddress(plugin,"AddonInit"));
            auto stop = reinterpret_cast<StopAddon>(GetProcAddress(plugin,"AddonUninit"));
            require(init && stop && init(plugin,library),"ReShade rejected FrameBridge");
            stopAddon = stop;
            puts("PASS: SDK host explicitly registered FrameBridge with ReShade.");
        }
        puts("PASS: official ReShade runtime created, FrameBridge.addon64 loaded.");
    }

    ~Host() {
        if (runtime) reshade::destroy_effect_runtime(runtime);
        if (stopAddon) stopAddon(plugin, library);
        if (plugin) FreeLibrary(plugin);
        if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
        // ReShade stays loaded until normal process teardown.
    }

    void tick() {
        MSG msg{};
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        require(IsWindow(hwnd) != FALSE,"Test window closed");
        std::vector<uint32_t> image(width*height,0xff163842u);
        for (UINT y=height/4; y<3*height/4; ++y)
            for (UINT x=width/4; x<3*width/4; ++x) image[y*width+x] = 0xff50c8adu;
        ctx->UpdateSubresource(color.get(),0,nullptr,image.data(),width*4,0);
        if (runtime) reshade::update_and_present_effect_runtime(runtime);
        check_hresult(swap->Present(0,0));
        Sleep(12);
    }

    void loadEffect() {
        auto end = GetTickCount64()+5000;
        do {
            tick();
            auto t = runtime->find_technique("FrameBridge.fx","FrameBridge");
            if (t.handle && runtime->find_texture_variable("FrameBridge.fx","FpsBridgeDepth").handle &&
                runtime->find_texture_variable("FrameBridge.fx","FpsBridgeMotion").handle) {
                runtime->set_effects_state(true);
                if (!runtime->get_technique_state(t)) runtime->set_technique_state(t,true);
                for (int i=0; i<4; ++i) tick();
                t = runtime->find_technique("FrameBridge.fx","FrameBridge");
                if (t.handle && runtime->get_technique_state(t)) {
                    puts("PASS: FrameBridge.fx compiled and enabled, both semantic variables found.");
                    return;
                }
            }
        } while (GetTickCount64()<end);
        throw std::runtime_error("FrameBridge.fx was not enabled");
    }

    void setTestInput(DXGI_FORMAT format, const float* value, com_ptr<ID3D11ShaderResourceView>& out) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = width; d.Height = height; d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = format;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        com_ptr<ID3D11Texture2D> texture;
        com_ptr<ID3D11RenderTargetView> rtv;
        check_hresult(device->CreateTexture2D(&d,nullptr,texture.put()));
        check_hresult(device->CreateRenderTargetView(texture.get(),nullptr,rtv.put()));
        check_hresult(device->CreateShaderResourceView(texture.get(),nullptr,out.put()));
        ctx->ClearRenderTargetView(rtv.get(),value);
    }

    void foreground() {
        ShowWindow(hwnd,SW_SHOW);
        // A console launcher may supply a hidden initial show state.
        if (!IsWindowVisible(hwnd)) ShowWindow(hwnd,SW_SHOWNORMAL);
        SetForegroundWindow(hwnd);
        UpdateWindow(hwnd);
        auto end = GetTickCount64()+3000;
        while (GetForegroundWindow()!= hwnd && GetTickCount64()<end) tick();
        require(GetForegroundWindow()==hwnd,"Test window was not in the foreground");
    }

    // Standard DX11 only. Let the runtime choose the depth buffer and the
    // add-on find velocity from the consumer. No binding or label API calls.
    void cameraProbe() {
        foreground();
        CameraTest camera(device.get());
        com_ptr<ID3D11VertexShader> vs;
        com_ptr<ID3D11PixelShader> ps;
        check_hresult(device->CreateVertexShader(g_Triangle,sizeof(g_Triangle),nullptr,vs.put()));
        check_hresult(device->CreatePixelShader(g_NativeScene,sizeof(g_NativeScene),nullptr,ps.put()));
        float constants[8]{8.f/width,-4.f/height,.25f,0,.4f};
        D3D11_BUFFER_DESC b{};
        b.ByteWidth = sizeof(constants);
        b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA cb{constants};
        com_ptr<ID3D11Buffer> params;
        check_hresult(device->CreateBuffer(&b,&cb,params.put()));
        D3D11_TEXTURE2D_DESC d{};
        d.Width=width; d.Height=height; d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
        d.Format = DXGI_FORMAT_R32_TYPELESS;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL;
        com_ptr<ID3D11Texture2D> z;
        check_hresult(device->CreateTexture2D(&d,nullptr,z.put()));
        D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
        ds.Format = DXGI_FORMAT_D32_FLOAT;
        ds.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        com_ptr<ID3D11DepthStencilView> dsv;
        check_hresult(device->CreateDepthStencilView(z.get(),&ds,dsv.put()));
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format=DXGI_FORMAT_R32_FLOAT;
        srv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MipLevels=1;
        check_hresult(device->CreateShaderResourceView(z.get(),&srv,depth.put()));
        const float clear[4]{};
        com_ptr<ID3D11ShaderResourceView> decoy;
        setTestInput(DXGI_FORMAT_R32G32_FLOAT,clear,velocity);
        setTestInput(DXGI_FORMAT_R32G32_FLOAT,clear,decoy);
        auto target = [&](ID3D11ShaderResourceView* input) {
            com_ptr<ID3D11Resource> tex;
            input->GetResource(tex.put());
            com_ptr<ID3D11RenderTargetView> out;
            check_hresult(device->CreateRenderTargetView(tex.get(),nullptr,out.put()));
            return out;
        };
        auto motion=target(velocity.get()), normals=target(decoy.get());
        com_ptr<ID3D11RenderTargetView> dest;
        check_hresult(device->CreateRenderTargetView(color.get(),nullptr,dest.put()));
        ID3D11RenderTargetView* rt[]{dest.get(),normals.get(),motion.get()};
        D3D11_VIEWPORT vp{0,0,float(width),float(height),0,1};
        ipc::Channel channel;
        bool opened=false;
        ipc::Notice n{};
        for (int mode=0; mode<3; ++mode) {
            const auto previous = n.id;
            for (int i=0;i<90;++i) {
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(vs.get(),nullptr,0);
                ctx->PSSetShader(ps.get(),nullptr,0);
                auto buffer=params.get();
                ctx->PSSetConstantBuffers(0,1,&buffer);
                ctx->RSSetViewports(1,&vp);
                ctx->ClearDepthStencilView(dsv.get(),D3D11_CLEAR_DEPTH,1,0);
                ctx->OMSetRenderTargets(3,rt,dsv.get());
                for (int j=0;j<16;++j) ctx->Draw(3,0);
                ctx->OMSetRenderTargets(0,nullptr,nullptr);
                camera.bind(ctx.get(),mode==1,depth.get(),mode==2 ? nullptr : velocity.get(),decoy.get());
                if (mode==1) ctx->Dispatch(1,1,1);
                else ctx->Draw(3,0);
                camera.unbind(ctx.get());
                ctx->ClearRenderTargetView(motion.get(),clear);
                tick();
                if (!opened) opened=channel.open(GetCurrentProcessId(),false);
                if (opened && channel.read(n) && n.id>previous && n.geometry==UINT(mode!=2)) break;
            }
            require(n.id>previous && n.geometry==UINT(mode!=2),"No matching automatic DX11 stream");
            if (mode!=2) verifyTexture(n);
            printf("PASS: automatic DX11 hook, %s.\n",mode==0 ? "PS" : mode==1 ? "CS" : "missing MV");
        }
        ctx->ClearState();
        ShowWindow(hwnd,SW_HIDE);
    }

    void probe() {
        const float z[]{.25f,0,0,0}, mv[]{-8,4,0,0};
        setTestInput(DXGI_FORMAT_R32_FLOAT,z,depth);
        setTestInput(DXGI_FORMAT_R16G16_FLOAT,mv,velocity);
        foreground();
        ipc::Channel channel;
        bool opened=false;
        uint64_t last=0;
        int frames=0;
        ipc::Notice n{};
        for (int i=0;i<45 && frames<4;++i) {
            runtime->update_texture_bindings("DEPTH",{reinterpret_cast<uint64_t>(depth.get())}, {});
            runtime->update_texture_bindings("FPS_MV_PIXELS",{reinterpret_cast<uint64_t>(velocity.get())}, {});
            tick();
            if (!opened) opened=channel.open(GetCurrentProcessId(),false);
            if (opened && channel.read(n) && n.geometry==1 && n.pid==GetCurrentProcessId() &&
                n.protocol==ipc::version && n.width==width && n.height==height && n.id>last) {
                last=n.id;
                ++frames;
            }
        }
        require(frames>=2,"No consecutive geometry stream from real runtime");
        printf("PASS: %d synthetic depth/MV frames via real ReShade, last ID %llu.\n", frames,
               static_cast<unsigned long long>(last));
        verifyTexture(n);
        runtime->update_texture_bindings("FPS_MV_PIXELS",{}, {});
        tick();
        require(channel.read(n) && n.id>last && n.geometry==0,"Motion loss did not clear geometry");
        runtime->update_texture_bindings("DEPTH",{}, {});
        tick();
        require(channel.read(n) && !n.protocol,"Stream was not closed after depth removal");
        ShowWindow(hwnd,SW_HIDE);
        puts("PASS: missing motion -> color only, missing depth -> stream closed.");
    }

    void verifyTexture(const ipc::Notice& n) {
        com_ptr<ID3D11Device> reader;
        com_ptr<ID3D11DeviceContext> queue;
        check_hresult(D3D11CreateDevice(adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,
            D3D11_SDK_VERSION,reader.put(),nullptr,queue.put()));
        require(!dx11capture::sameDevice(device.get(),reader.get()),"Two devices on one GPU accepted as aliases");
        com_ptr<ID3D11Texture2D> shared;
        check_hresult(reader.as<ID3D11Device1>()->OpenSharedResourceByName(
            ipc::textureName(n).c_str(),DXGI_SHARED_RESOURCE_READ,IID_PPV_ARGS(shared.put())));
        D3D11_TEXTURE2D_DESC d{};
        d.Width=d.Height=d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.Format=ipc::format; d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        com_ptr<ID3D11Texture2D> sample;
        check_hresult(reader->CreateTexture2D(&d,nullptr,sample.put()));
        auto mutex=shared.as<IDXGIKeyedMutex>();
        require(mutex->AcquireSync(0,1000)==S_OK,"Shared GPU texture busy");
        D3D11_BOX pixel{0,height,0,1,height+1,1};
        queue->CopySubresourceRegion(sample.get(),0,0,0,0,shared.get(),0,&pixel);
        check_hresult(mutex->ReleaseSync(0));
        D3D11_MAPPED_SUBRESOURCE map{};
        check_hresult(queue->Map(sample.get(),0,D3D11_MAP_READ,0,&map));
        auto fp=static_cast<const uint16_t*>(map.pData);
        printf("Shared texel (FP16): %04x %04x %04x %04x\n",fp[0],fp[1],fp[2],fp[3]);
        bool good=fp[0]==0xc800 && fp[1]==0x4400 && fp[2]==0x3400 && !fp[3];
        queue->Unmap(sample.get(),0);
        require(good,"Wrong vector or depth in shared output");
        puts("PASS: second DX11 device read motion (-8,+4) px and depth 0.25.");
    }
};

int wmain(int argc, wchar_t** argv) {
    try {
        setvbuf(stdout,nullptr,_IONBF,0);
        bool probe=argc==2 && std::wstring_view(argv[1])==L"--probe";
        bool automatic=argc==2 && std::wstring_view(argv[1])==L"--autoload";
        bool camera=argc==2 && std::wstring_view(argv[1])==L"--camera";
        require(argc==1 || probe || automatic || camera,"Usage: RuntimeTest.exe [--autoload | --probe | --camera]");
        winrt::init_apartment();
        Host host;
        host.open(automatic || camera);
        if (camera) { host.cameraProbe(); return 0; }
        if (automatic) return 0;
        host.loadEffect();
        if (probe) host.probe();
        return 0;
    } catch (const winrt::hresult_error& e) {
        fprintf(stderr,"Runtime check HRESULT 0x%08x: %s\n",unsigned(e.code().value),winrt::to_string(e.message()).c_str());
    } catch (const std::exception& e) {
        fprintf(stderr,"Runtime check: %s\n",e.what());
    }
    return 1;
}
