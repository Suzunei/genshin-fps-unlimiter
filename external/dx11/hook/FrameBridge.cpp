#include <reshade.hpp>
#include "Dx11Hook.h"
#include "../FramePublisher.h"
#include <atomic>
#include <mutex>
#include <memory>

namespace {
namespace api = reshade::api;
using Event = reshade::addon_event;
using winrt::com_ptr;
dx11capture::inputs::Profile profile;

void loadProfile() {
    profile = {};
    char id[64]{}, slot[16]{};
    size_t length = sizeof(id)-1;
    if (!reshade::get_config_value(nullptr,"FrameBridge","MotionShader",id,&length)) return;
    length = sizeof(slot)-1;
    const bool found = reshade::get_config_value(nullptr,"FrameBridge","MotionSlot",slot,&length);
    UINT number = 0;
    auto end = slot+std::strlen(slot);
    auto parsed = std::from_chars(slot,end,number);
    if (!found || parsed.ec != std::errc{} || parsed.ptr != end || !profile.set(id,number))
        reshade::log::message(reshade::log::level::warning,"Ignoring invalid FrameBridge MotionShader/MotionSlot.");
}

struct Bridge {
    api::effect_runtime* runtime;
    ID3D11DeviceContext* context;
    dx11capture::Dx11Hook hook;
    std::unique_ptr<dx11capture::FramePublisher> publisher;
    uint64_t frameId = 0;
    explicit Bridge(api::effect_runtime* r, ID3D11DeviceContext* c) : runtime(r), context(c), hook(c) {}
};

// ReShade may report deferred lists or several swap chains. Only track the
// foreground runtime's immediate list. Suppress callbacks during publication.
std::atomic<api::command_list*> tracked{};
std::atomic<bool> drew{};
std::atomic<bool> watchPixel{}, watchCompute{};
std::recursive_mutex guard;
std::unique_ptr<Bridge> active;
ULONGLONG retryAfter = 0;

void stop() {
    tracked = nullptr;
    drew = false;
    watchPixel = watchCompute = false;
    active.reset();
}

void onDestroy(api::effect_runtime* runtime) {
    std::lock_guard lock(guard);
    if (active && active->runtime == runtime) stop();
}

void onInitPipeline(api::device* device, api::pipeline_layout, uint32_t count,
                    const api::pipeline_subobject* parts, api::pipeline pipeline) {
    if (!pipeline.handle || !parts || count != 1 || device->get_api() != api::device_api::d3d11) return;
    auto& part = parts[0];
    if ((part.type != api::pipeline_subobject_type::pixel_shader &&
         part.type != api::pipeline_subobject_type::compute_shader) || part.count != 1 || !part.data) return;
    auto& shader = *static_cast<const api::shader_desc*>(part.data);
    dx11capture::inputs::inspect(reinterpret_cast<ID3D11DeviceChild*>(pipeline.handle),
                                shader.code,shader.code_size,profile);
}

void onBindPipeline(api::command_list* list, api::pipeline_stage stage, api::pipeline pipeline) {
    if (!list || list != tracked.load()) return;
    if (stage != api::pipeline_stage::pixel_shader && stage != api::pipeline_stage::compute_shader) return;
    auto slots = dx11capture::inputs::lookup(reinterpret_cast<ID3D11DeviceChild*>(pipeline.handle));
    auto& watch = stage == api::pipeline_stage::pixel_shader ? watchPixel : watchCompute;
    watch = slots.motion < dx11capture::inputs::missing;
}

void sampleMotion(api::command_list* list, bool compute) {
    std::lock_guard lock(guard);
    if (active && list == tracked.load()) active->hook.onSample(compute);
}

void onTargets(api::command_list* list, uint32_t count, const api::resource_view* views,
               api::resource_view /* dsv deliberately unused */) {
    if (!list || list != tracked.load()) return;
    std::lock_guard lock(guard);
    if (!active || list != tracked.load()) return;
    if (drew.exchange(false)) active->hook.onDraw();
    ID3D11RenderTargetView* rt[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    if (views && count <= ARRAYSIZE(rt)) {
        for (UINT i = 0; i < count; ++i)
            rt[i] = reinterpret_cast<ID3D11RenderTargetView*>(views[i].handle);
    }
    active->hook.onTargets(count, rt);
}

bool onDraw(api::command_list* list, uint32_t vertices, uint32_t instances, uint32_t, uint32_t) {
    if (vertices && instances && list && list == tracked.load()) {
        drew.store(true);
        if (watchPixel.load()) sampleMotion(list,false);
    }
    return false;
}
bool onDispatch(api::command_list* list, uint32_t x, uint32_t y, uint32_t z) {
    if (x && y && z && list && list == tracked.load() && watchCompute.load()) sampleMotion(list,true);
    return false;
}
bool onIndexed(api::command_list* list, uint32_t indices, uint32_t instances, uint32_t, int32_t, uint32_t) {
    return onDraw(list, indices, instances, 0, 0);
}

com_ptr<ID3D11ShaderResourceView> binding(api::effect_runtime* runtime, const char* name) {
    auto variable = runtime->find_texture_variable("FrameBridge.fx", name);
    api::resource_view view{};
    if (variable.handle) runtime->get_texture_binding(variable, &view, nullptr);
    com_ptr<ID3D11ShaderResourceView> result;
    if (view.handle) {
        auto native = reinterpret_cast<ID3D11View*>(view.handle);
        native->QueryInterface(IID_PPV_ARGS(result.put()));
    }
    return result;
}

bool enabled(api::effect_runtime* runtime, const char* name, bool fallback) {
    char value[16]{};
    return runtime->get_preprocessor_definition(name, value) ? value[0] == '1' : fallback;
}

void onPresent(api::effect_runtime* runtime) {
    if (runtime->get_device()->get_api() != api::device_api::d3d11) return;
    std::lock_guard lock(guard);
    try {
        HWND window = static_cast<HWND>(runtime->get_hwnd());
        if (!window || window != GetForegroundWindow() || IsIconic(window) || !runtime->get_effects_state()) {
            if (active && active->runtime == runtime) stop();
            return;
        }
        if (GetTickCount64() < retryAfter) return;
        tracked = nullptr;
        auto depth = binding(runtime, "FpsBridgeDepth");
        // Respect the runtime's permission and depth selection. Do not
        // search for a substitute DSV if it withheld the semantic.
        static bool waitingForDepth = false;
        if (!depth) {
            if (!waitingForDepth)
                reshade::log::message(reshade::log::level::info,"DX11 frame bridge waiting for public DEPTH.");
            waitingForDepth = true;
            stop();
            return;
        }
        waitingForDepth = false;
        auto queue = runtime->get_command_queue();
        auto context = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
        auto buffer = reinterpret_cast<ID3D11Resource*>(runtime->get_current_back_buffer().handle);
        com_ptr<ID3D11Texture2D> color;
        if (!context || !buffer || FAILED(buffer->QueryInterface(IID_PPV_ARGS(color.put())))) {
            stop();
            return;
        }
        if (!active || active->runtime != runtime || active->context != context) {
            stop();
            active = std::make_unique<Bridge>(runtime, context);
        }
        auto& state = *active;
        if (drew.exchange(false)) state.hook.onDraw();
        auto motion = binding(runtime, "FpsBridgeMotion");
        auto data = state.hook.complete(++state.frameId, color.get(), depth.get(), motion.get(),
            enabled(runtime, "RESHADE_DEPTH_INPUT_IS_REVERSED", true),
            enabled(runtime, "FPS_BRIDGE_FLIP_UV_Y", false));
        if (data && !state.publisher) {
            state.publisher = std::make_unique<dx11capture::FramePublisher>(context);
            reshade::log::message(reshade::log::level::info, "DX11 frame bridge found compatible depth and motion.");
        }
        if (!state.publisher && state.frameId == 120)
            reshade::log::message(reshade::log::level::info,
                "DX11 frame bridge: DEPTH bound, no compatible depth/MV pair. Check resolution, format and motion binding.");
        if (state.publisher)
            winrt::check_hresult(state.publisher->publish(state.frameId, color.get(), data));
        // A shader may stay bound across Present or precede first activation.
        watchPixel = dx11capture::inputs::current(context,false).motion < dx11capture::inputs::missing;
        watchCompute = dx11capture::inputs::current(context,true).motion < dx11capture::inputs::missing;
        tracked = queue->get_immediate_command_list();
    } catch (...) {
        stop();
        retryAfter = GetTickCount64() + 2000;
        reshade::log::message(reshade::log::level::warning, "DX11 frame bridge unavailable. Using external capture.");
    }
}
} // namespace

extern "C" __declspec(dllexport) bool AddonInit(HMODULE self, HMODULE runtime) {
    if (!reshade::register_addon(self, runtime)) return false;
    loadProfile();
    reshade::register_event<Event::init_pipeline>(onInitPipeline);
    reshade::register_event<Event::bind_pipeline>(onBindPipeline);
    reshade::register_event<Event::dispatch>(onDispatch);
    reshade::register_event<Event::bind_render_targets_and_depth_stencil>(onTargets);
    reshade::register_event<Event::draw>(onDraw);
    reshade::register_event<Event::draw_indexed>(onIndexed);
    reshade::register_event<Event::reshade_present>(onPresent);
    reshade::register_event<Event::reshade_reloaded_effects>(onDestroy);
    reshade::register_event<Event::destroy_effect_runtime>(onDestroy);
    return true;
}
extern "C" __declspec(dllexport) void AddonUninit(HMODULE self, HMODULE runtime) {
    reshade::unregister_event<Event::init_pipeline>(onInitPipeline);
    reshade::unregister_event<Event::bind_pipeline>(onBindPipeline);
    reshade::unregister_event<Event::dispatch>(onDispatch);
    reshade::unregister_event<Event::bind_render_targets_and_depth_stencil>(onTargets);
    reshade::unregister_event<Event::draw>(onDraw);
    reshade::unregister_event<Event::draw_indexed>(onIndexed);
    reshade::unregister_event<Event::reshade_present>(onPresent);
    reshade::unregister_event<Event::reshade_reloaded_effects>(onDestroy);
    reshade::unregister_event<Event::destroy_effect_runtime>(onDestroy);
    std::lock_guard lock(guard);
    stop();
    reshade::unregister_addon(self, runtime);
}
