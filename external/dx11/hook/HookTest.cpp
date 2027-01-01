#include <reshade.hpp>
#include <cstdlib>
#include <map>
#include "HookStubs.h"
#include <winrt/base.h>
using winrt::check_bool;
#include "IpcTest.h"
#include "../CameraTest.h"

// A local SDK test double, not the ReShade runtime. The plug-in, registered
// callbacks, DX11 resources, two processes and interpolation path are real.
namespace api = reshade::api;
using Event = reshade::addon_event;
static std::map<Event, void*> events;
static void* registered;
extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void* module, uint32_t version) {
    if (registered || version != RESHADE_API_VERSION) return false;
    registered = module;
    return true;
}
extern "C" __declspec(dllexport) bool ReShadeUnregisterAddon(void* module) {
    if (module != registered) return false;
    registered = nullptr;
    return true;
}
extern "C" __declspec(dllexport) void ReShadeRegisterEvent(Event ev, void* callback) {
    events.emplace(ev, callback);
}
extern "C" __declspec(dllexport) void ReShadeUnregisterEvent(Event ev, void* callback) {
    if (events.at(ev) == callback) events.erase(ev);
}
extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char* message) {
    std::puts(message);
}
extern "C" __declspec(dllexport) bool ReShadeGetConfigValue(void*,api::effect_runtime*,
        const char* section,const char* key,char* value,size_t* size) {
    if (strcmp(section,"FrameBridge")) return false;
    if (!strcmp(key,"MotionSlot") && *size>=3) {
        memcpy(value,"11",3);
        *size=3;
        return true;
    }
    if (strcmp(key,"MotionShader") || *size<33) return false;
    for (int i=0;i<16;++i) sprintf_s(value+i*2,3,"%02x",unsigned(g_CameraCS[i+4]));
    *size=33;
    return true;
}

template<Event ev>
static auto callback() {
    return reinterpret_cast<typename reshade::addon_event_traits<ev>::decl>(events.at(ev));
}

struct Device final : api::Stub_device {
    api::device_api get_api() const override { return api::device_api::d3d11; }
};
struct Queue final : api::Stub_command_queue {
    ID3D11DeviceContext* context{};
    api::Stub_command_list list;
    api::command_list* get_immediate_command_list() override { return &list; }
    uint64_t get_native() const override { return reinterpret_cast<uint64_t>(context); }
};
struct Runtime final : api::Stub_effect_runtime {
    Device device;
    Queue queue;
    Texture color, depth, motion;
    bool pixels = false, exposeDepth = true, reverse = true;

    // No window contents are read. All input textures are generated below.
    void* get_hwnd() const override { return GetForegroundWindow(); }
    bool get_effects_state() const override { return true; }
    api::device* get_device() override { return &device; }
    api::command_queue* get_command_queue() override { return &queue; }
    api::resource get_back_buffer(uint32_t) override {
        return {reinterpret_cast<uint64_t>(color.tex.get())};
    }
    uint32_t get_current_back_buffer_index() const override { return 0; }
    api::effect_texture_variable find_texture_variable(const char* file, const char* name) const override {
        if (strcmp(file,"FrameBridge.fx")) return {};
        if (!strcmp(name,"FpsBridgeDepth")) return {1};
        if (!strcmp(name,"FpsBridgeMotion")) return {2};
        return {};
    }
    void get_texture_binding(api::effect_texture_variable var, api::resource_view* view,
                             api::resource_view*) const override {
        if (var.handle == 1 && exposeDepth) view->handle = reinterpret_cast<uint64_t>(depth.srv.get());
        if (var.handle == 2 && pixels) view->handle = reinterpret_cast<uint64_t>(motion.srv.get());
    }
    bool get_preprocessor_definition(const char* key, char* value, size_t* length) const override {
        if (strcmp(key, "RESHADE_DEPTH_INPUT_IS_REVERSED") || *length < 2) return false;
        value[0] = reverse ? '1' : '0'; value[1] = '\0'; *length = 2;
        return true;
    }
};

static void runHost(Gpu& gpu, const char* token) {
    IpcSteps sync(winrt::to_hstring(token).c_str());
    wchar_t path[MAX_PATH]{};
    check_bool(GetModuleFileNameW(nullptr, path, MAX_PATH) != 0);
    std::wstring filename(path);
    filename.resize(filename.find_last_of(L'\\')+1);
    filename += L"FrameBridge.addon64";
    HMODULE addon = LoadLibraryExW(filename.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    check_bool(addon != nullptr);
    auto init = reinterpret_cast<bool(*)(HMODULE,HMODULE)>(GetProcAddress(addon, "AddonInit"));
    auto shutdown = reinterpret_cast<void(*)(HMODULE,HMODULE)>(GetProcAddress(addon, "AddonUninit"));
    auto self = GetModuleHandleW(nullptr);
    require(init && shutdown && init(addon, self) && events.size() == 9, "Registration failed");
    Runtime runtime;
    runtime.queue.context = gpu.ctx.get();
    auto list = &runtime.queue.list;
    auto present = callback<Event::reshade_present>();
    auto bind = callback<Event::bind_render_targets_and_depth_stencil>();
    auto draw = callback<Event::draw>();
    CameraTest camera(gpu.device.get());
    auto shader = [&](auto* object, auto& code, api::pipeline_subobject_type type) {
        api::shader_desc desc{code,sizeof(code)};
        api::pipeline_subobject part{type,1,&desc};
        api::pipeline handle{reinterpret_cast<uint64_t>(object)};
        callback<Event::init_pipeline>()(&runtime.device,{},1,&part,handle);
        return handle;
    };
    auto ps = shader(camera.ps.get(),g_CameraPS,api::pipeline_subobject_type::pixel_shader);
    auto cs = shader(camera.cs.get(),g_CameraCS,api::pipeline_subobject_type::compute_shader);
    auto wait = [&] {
        require(WaitForSingleObject(sync.advance.get(), 10000) == WAIT_OBJECT_0, "Consumer timed out");
    };
    Size s{};
    Texture label, second, unmarked;
    auto prepare = [&](UINT width) {
        s = {width,192};
        runtime.color = gpu.make(s);
        runtime.depth = gpu.make(s, DXGI_FORMAT_R32_FLOAT);
        runtime.motion = gpu.make(s, DXGI_FORMAT_R16G16_FLOAT);
        label = gpu.make(s, DXGI_FORMAT_R16G16_FLOAT);
        second = gpu.make(s, DXGI_FORMAT_R16G16_FLOAT);
        unmarked = gpu.make(s, DXGI_FORMAT_R16G16_FLOAT);
        const char name[] = "_CameraMotionVectorsTexture";
        for (auto t : {label.tex.get(), second.tex.get()})
            check_hresult(t->SetPrivateData(WKPDID_D3DDebugObjectName, sizeof(name)-1, name));
        Gpu::Params dims{float(width),192,float(width),192,0,0,1,1};
        gpu.ctx->UpdateSubresource(gpu.params.get(), 0, nullptr, &dims, 0, 0);
    };
    auto render = [&](Texture& target) {
        auto rtv = target.rtv.get();
        api::resource_view view{reinterpret_cast<uint64_t>(rtv)};
        gpu.ctx->OMSetRenderTargets(1, &rtv, nullptr);
        bind(list, 1, &view, {});
        require(!draw(list, 3, 1, 0, 0), "Host draw suppressed");
        gpu.draw(gpu.copy, rtv, s, runtime.motion);
        bind(list, 0, nullptr, {});
        const float zero[4]{};
        gpu.ctx->ClearRenderTargetView(rtv,zero); // reuse before presentation
    };
    prepare(320);
    for (UINT i = 1; i <= 12; ++i) {
        wait();
        if (i == 11) prepare(384);
        if (i == 7) present(&runtime); // reader skips frame 7
        std::vector<UINT> input(s.w*s.h);
        for (UINT j = 0; j < input.size(); ++j) {
            auto v = std::clamp(int(j % s.w) - ((i&1) ? 64 : 96), 0, 255);
            input[j] = 0xff000000 | v * 0x010101;
        }
        gpu.ctx->UpdateSubresource(runtime.color.tex.get(), 0, nullptr, input.data(), s.w*4, 0);
        float z[4]{i == 3 ? .15f : .75f};
        gpu.ctx->ClearRenderTargetView(runtime.depth.rtv.get(), z);
        runtime.pixels = i == 1;
        float mv[4]{runtime.pixels ? 32.f : ((i&1) ? -32.f : 32.f)/s.w};
        gpu.ctx->ClearRenderTargetView(runtime.motion.rtv.get(), mv);
        if (i==2 || i==3 || i==11 || i==12) {
            bool compute = i%2==0;
            auto stage = compute ? api::pipeline_stage::compute_shader : api::pipeline_stage::pixel_shader;
            auto sample = [&](ID3D11ShaderResourceView* view) {
                camera.bind(gpu.ctx.get(),compute,runtime.depth.srv.get(),view,unmarked.srv.get());
                callback<Event::bind_pipeline>()(list,stage,compute ? cs : ps);
                if (compute) {
                    require(!callback<Event::dispatch>()(list,1,1,1),"Host dispatch suppressed");
                    gpu.ctx->Dispatch(1,1,1);
                } else {
                    require(!draw(list,3,1,0,0),"Host draw suppressed");
                    gpu.ctx->Draw(3,0);
                }
                camera.unbind(gpu.ctx.get());
                callback<Event::bind_pipeline>()(list,stage,{});
            };
            sample(runtime.motion.srv.get());
            const float zero[4]{};
            gpu.ctx->ClearRenderTargetView(runtime.motion.rtv.get(),zero);
        } else if (!runtime.pixels) {
            render(i == 4 ? unmarked : label);
            if (i==8) render(second); // ambiguous candidates must be rejected
        }
        present(&runtime);
        check_bool(SetEvent(sync.done.get()));
    }

    wait();
    callback<Event::reshade_reloaded_effects>()(&runtime);
    runtime.reverse = false;
    runtime.pixels = true;
    for (int k = 1; k <= 192; ++k) {
        float gray = float(k) / 255;
        float rgb[4]{gray,gray,gray,1};
        float motion[4]{(k&1) ? 1.f : -1.f, (k&2) ? 2.f : -2.f};
        float depth[4]{(k&4) ? .5f : .25f};
        gpu.ctx->ClearRenderTargetView(runtime.color.rtv.get(),rgb);
        gpu.ctx->ClearRenderTargetView(runtime.motion.rtv.get(),motion);
        gpu.ctx->ClearRenderTargetView(runtime.depth.rtv.get(),depth);
        present(&runtime);
        if (k % 4 == 0) Sleep(2);
    }
    check_bool(SetEvent(sync.done.get()));
    wait();
    runtime.exposeDepth = false;
    present(&runtime);
    // Verify the bridge stopped on missing permission, before unloading it.
    dx11capture::ipc::Channel link;
    dx11capture::ipc::Notice n{};
    require(!link.open(GetCurrentProcessId(),false) || (link.read(n) && !n.protocol), "Depth revocation ignored");
    callback<Event::destroy_effect_runtime>()(&runtime);
    shutdown(addon, self);
    require(!registered && events.empty(), "Callbacks leaked");
    check_bool(FreeLibrary(addon));
    check_bool(SetEvent(sync.done.get()));
}

int main(int argc, char** argv) {
    try {
        winrt::init_apartment();
        Gpu gpu;
        if (argc == 3 && !strcmp(argv[1],"--test-publisher")) runHost(gpu, argv[2]);
        else if (argc == 1) {
            puts("Testing FrameBridge.addon64 with a simulated ReShade SDK host and real DX11 textures.");
            testIpc(gpu);
            puts("PASS: registration, explicit/labelled motion, reflected PS, stripped CS profile, conflicts, depth revocation, detach.");
        } else return 2;
        return 0;
    } catch (const winrt::hresult_error& e) {
        std::fprintf(stderr, "Hook test HRESULT 0x%08x\n", unsigned(e.code().value));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Hook test: %s\n", e.what());
    }
    return 1;
}
