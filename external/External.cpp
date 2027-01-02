#include "Hotkeys.h"
#include "Window.h"
#include "Pacing.h"
#include "WindowTest.h"
#include "Compare.h"
#include "quick/Test.h"
#include "FrameReceiver.h"
#include "IpcTest.h"
#include <chrono>
#include <string>

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct Game {
    DWORD pid;
    HWND hwnd{};
    UINT64 largest{};

    bool find() {
        hwnd = nullptr;
        largest = 0;
        EnumWindows([](HWND w, LPARAM ptr) -> BOOL {
            auto& game = *reinterpret_cast<Game*>(ptr);
            DWORD owner{};
            GetWindowThreadProcessId(w, &owner);
            if (owner == game.pid && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) {
                auto s = extent(screenClient(w));
                UINT64 area = UINT64(s.w)*s.h;
                if (s.w >= 320 && s.h >= 180 && area > game.largest) {
                    game.hwnd = w;
                    game.largest = area;
                }
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(this));
        return hwnd != nullptr;
    }
    bool alive() const {
        DWORD owner{};
        return GetWindowThreadProcessId(hwnd, &owner) && owner == pid;
    }
};

struct Monitor {
    RECT bounds{};
    double hz{};
    HMONITOR handle{};
    void refresh(HWND hwnd) {
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        check_bool(GetMonitorInfoW(monitor, &info));
        bounds = info.rcMonitor;
        handle = monitor;
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        hz = EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)
            && mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 60;
    }
};

static void testPacing(Gpu& gpu) {
    Cadence clock;
    int64_t t = 10000000;
    require(!clock.accept(t), "First frame interpolated");
    for (int i=0;i<48;++i) {
        t += i%2 ? 208333 : 125000;
        require(clock.accept(t), "60 Hz jitter disabled interpolation");
        if (i>=5) {
            require(clock.syncInterval(2,240)==2, "2x at 240 Hz needs two blanks");
            require(clock.syncInterval(4,240)==1, "4x at 240 Hz needs one blank");
        }
    }
    require(!clock.accept(t), "Repeated timestamp");
    for (int i=0;i<40;++i) require(clock.accept(t += 62500), "Fast source rejected");
    for (int i=0;i<40;++i) require(clock.accept(t += 260000), "Slow source rejected");
    require(!clock.accept(t += 900000), "Gap should restart history");
    require(clock.accept(t += 166667), "First valid pair after gap was skipped");
    require(!clock.accept(t -= 50000), "Backwards timestamp accepted");

    // Exercise the same message queue as the runtime without sending
    // keyboard events to the desktop or registering any global keys.
    bool enabled = true;
    unsigned selected = 4;
    Sampling quality = Sampling::Native;
    bool quick = false;
    bool hybrid = false;
    auto send = [&](UINT id) {
        check_bool(PostThreadMessageW(GetCurrentThreadId(), WM_HOTKEY, id, 0));
        require(messages(enabled, &selected, &quality, &quick, &hybrid), "Unexpected quit");
    };
    require(messages(enabled,&selected), "Could not create local queue");
    send(4);
    require(quality==Sampling::QHD && selected==4, "2K changed 4x");
    send(5);
    send(4);
    require(quick && quality==Sampling::QHD && selected==4, "QuickSR changed 2K or 4x");
    send(6);
    require(hybrid && quick && selected==4,"Hybrid reset QuickSR or multiplier");
    send(3);
    require(quality==Sampling::QHD && selected==2 && enabled, "4x to 2x changed quality");
    require(quick && hybrid, "2x reset neural selection");
    send(6);
    require(!hybrid && quick && selected==2,"Motion reset QuickSR or multiplier");
    send(5);
    require(!quick && quality==Sampling::QHD && selected==2, "FSR restore changed 2x");
    send(4);
    require(quality==Sampling::UHD && selected==2, "4K changed 2x");
    send(1);
    clock = {};
    send(1);
    require(selected==2 && enabled, "Pause reset the multiplier");
    send(3);
    require(selected==4 && enabled, "2x to 4x failed");
    require(quality==Sampling::UHD, "Pause or rate reset sampling");
    send(4);
    require(quality==Sampling::Native && selected==4, "Native selection changed 4x");
    selected=1;
    send(3);
    require(selected==1, "Scale-only mode should not enable generation");
    puts("PASS: manual 4x/2x toggle, pause/resume, timestamp reset and fixed-rate pacing.");

    // Include a partial tile and make the only changed pixel its bottom-right corner.
    const Size s{321,191};
    auto src = gpu.make(s);
    Pipeline pipe(gpu, s, s, false, true, MotionBackend::Hlsl);
    FrameChange check;
    std::vector<UINT> pixels(s.w*s.h, 0xff205080u);
    auto push = [&] {
        gpu.ctx->UpdateSubresource(src.tex.get(), 0, nullptr, pixels.data(), s.w*4, 0);
        pipe.push(src.tex.get(), {0,0,0,s.w,s.h,1});
    };
    push();
    push();
    require(!check.changed(pipe), "Identical input was accepted");
    pixels[0] ^= 0xff000000u;
    push();
    require(!check.changed(pipe), "Alpha-only change was accepted");
    pixels.back() ^= 1;
    push();
    require(check.changed(pipe), "One-bit edge change was lost");
    push();
    require(!check.changed(pipe), "Change flag was not cleared");
    pixels[0] ^= 0x10000;
    push();
    require(check.changed(pipe), "First pixel change was lost");
    puts("PASS: WGC RGB duplicate rejection, edge changes, pauses, jitter and refresh pacing.");
}


struct TimerResolution {
    TimerResolution() { timeBeginPeriod(1); }
    ~TimerResolution() { timeEndPeriod(1); }
};

static int run(Gpu& gpu, Game game, bool scale, bool generate, MotionBackend backend, unsigned rate,
               bool benchmark, bool compareQuick, bool quick, bool hybrid, bool compareHybrid) {
    // Avoid stacking two overlays on the same game when a shortcut is started twice.
    auto name = L"Local\\GenshinExternalDisplay-" + std::to_wstring(game.pid);
    winrt::handle instance{CreateMutexW(nullptr, FALSE, name.c_str())};
    if (!instance) winrt::throw_last_error();
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        puts("该游戏窗口已有外部显示在运行，请使用原控制台中的快捷键。");
        return 0;
    }
    DisplayHotkeys hotkeys(generate,scale);
    Sampling quality = Sampling::Native;
    SamplingComparison comparison;
    comparison.active = benchmark || compareQuick || compareHybrid;
    comparison.motion = compareHybrid;
    comparison.neural = compareQuick;
    if (!generate) rate = 1;
    else printf("Manual multiplier: %ux\n",rate);
    bool enabled = true;
    auto deadline = Clock::now() + 60s;
    while (!game.find()) {
        if (Clock::now() > deadline) throw std::runtime_error("No game window found within 60 s.");
        if (!messages(enabled, &rate, &quality, &quick, &hybrid)) return 0;
        Sleep(100);
    }

    TimerResolution timer;
    Monitor monitor;
    std::unique_ptr<Capture> capture;
    std::unique_ptr<Display> display;
    std::unique_ptr<Pipeline> pipe;
    RECT lastBounds{};
    Cadence timing;
    int fours = 0, twos = 0;
    FrameChange compare;
    int repeats = 0;
    auto lastFrame = Clock::now(), stats = lastFrame, nextCheck = lastFrame;
    int frames = 0, generated = 0, geometric = 0, optical = 0, ai = 0;
    FrameReceiver receiver(game.pid);
    GUID stream{};
    bool paused = false;
    while (messages(enabled, &rate, &quality, &quick, &hybrid) && game.alive()) {
        auto now = Clock::now();
        RECT client = screenClient(game.hwnd);
        Size input = extent(client);
        if (now >= nextCheck || MonitorFromWindow(game.hwnd, MONITOR_DEFAULTTONEAREST) != monitor.handle) {
            const auto oldHz = monitor.hz;
            monitor.refresh(game.hwnd);
            if (oldHz != monitor.hz) {
                timing = {};
                if (display) display->hud.reset();
            }
            nextCheck = now + 1s;
        }
        Size screen = extent(monitor.bounds);
        bool enlarge = scale && input.w < screen.w && input.h < screen.h;
        RECT bounds = enlarge ? monitor.bounds : client;
        if (!enabled || GetForegroundWindow() != game.hwnd || IsIconic(game.hwnd) ||
            !IsWindowVisible(game.hwnd) || input.w < 320 || input.h < 180) {
            if (!paused) {
                if (display) display->hide();
                capture.reset();
                receiver.reset();
                stream = {};
                if (pipe) pipe->resetShared();
                timing = {};
                comparison.restart();
                paused = true;
                puts("Waiting for active game window.");
            }
            MsgWaitForMultipleObjectsEx(0, nullptr, 60, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        paused = false;
        if (!pipe || input != pipe->input || !EqualRect(&bounds, &lastBounds)) {
            comparison.restart();
            display.reset();
            pipe.reset();
            display = std::make_unique<Display>(gpu, bounds, game.hwnd);
            pipe = std::make_unique<Pipeline>(gpu, input, extent(bounds), scale, generate, backend);
            if (comparison.active && compareQuick)
                quality = pipe->nativeScale ? Sampling::Native : Sampling::QHD;
            if (enlarge) {
                const LONG x = LONG(pipe->x), y = LONG(pipe->y);
                const RECT viewport{x,y,x+LONG(pipe->area.w),y+LONG(pipe->area.h)};
                display->pointer.emplace(gpu, display->composition.get(), display->visual.get(), game.hwnd, viewport);
            }
            lastBounds = bounds;
            receiver.reset();
            stream = {};
            timing = {};
            printf("%ux%u -> %ux%u @ %.0f Hz | FSR 1: %s | motion interpolation: %s\n",
                input.w, input.h, pipe->area.w, pipe->area.h, monitor.hz, pipe->scale ? "on" : "1:1",
                generate ? (rate == 4 ? "manual 4x" : "manual 2x") : "off");
        }
        auto stopQuick = [&] {
            pipe->setQuick(false);
            quick = false;
            comparison.active = false;
            printf("Using FSR 1 | %s | %ux\n",samplingName(quality),rate);
        };
        if (quick != bool(pipe->sr)) {
            try {
                pipe->setQuick(quick);
                if (display->visible && quick) pipe->prepareColor(false);
                printf("Backend: %s | %ux\n",quick ? "QuickSRNet 1.5x" : "FSR 1",rate);
            } catch (const std::exception& e) {
                fprintf(stderr,"QuickSR unavailable: %s\n",e.what());
                stopQuick();
            } catch (const winrt::hresult_error& e) {
                fprintf(stderr,"QuickSR initialization HRESULT 0x%08x\n",unsigned(e.code().value));
                stopQuick();
            }
            if (display->visible) display->present(*pipe,false,1,rate);
        }
        if (hybrid != bool(pipe->hybrid)) {
            try {
                pipe->setHybrid(hybrid);
                printf("Interpolation: %s | %ux\n",hybrid ? "RIFE 4.22 Lite" : "standard",rate);
            } catch (const std::exception& e) {
                fprintf(stderr,"Hybrid unavailable: %s\n",e.what());
                hybrid = comparison.active = false;
            } catch (const winrt::hresult_error& e) {
                fprintf(stderr,"Hybrid HRESULT 0x%08x\n",unsigned(e.code().value));
                hybrid = comparison.active = false;
            }
            if (display->visible) display->present(*pipe,false,1,rate);
        }
        if (quality != pipe->sampling) {
            try {
                pipe->setSampling(quality);
            } catch (const winrt::hresult_error& e) {
                printf("Cannot allocate %s textures (0x%08x), keeping %s.\n",
                       samplingName(quality), unsigned(e.code().value), samplingName(pipe->sampling));
                quality = pipe->sampling;
                comparison.active = false;
            }
            printf("Sampling: %s | raster %ux%u -> viewport %ux%u | %ux\n",
                   samplingName(quality),pipe->raster.w,pipe->raster.h,pipe->area.w,pipe->area.h,rate);
            // A static WGC image may have no more distinct frames to present.
            if (display->visible) display->present(*pipe, false, 1, rate);
        }
        // A still menu can have zero new source frames. Track its cursor
        // independently of WGC arrival, duplicate rejection and frame pacing.
        if (display->pointer) {
            display->pointerClient = client;
            if (display->visible) display->pointer->update(client);
        }
        HANDLE event{};
        int64_t stamp{};
        std::optional<dx11capture::ipc::Notice> shared;
        if (generate && backend != MotionBackend::Hlsl) shared = receiver.receive(*pipe);
        if (shared) {
            if (stream != shared->stream) {
                timing = {};
                display->hud.reset();
                comparison.restart();
                stream = shared->stream;
                capture.reset();
                stats = Clock::now();
                frames = generated = geometric = optical = ai = repeats = fours = twos = 0;
                puts("Source: D3D11 shared color, depth + MV when available.");
            }
            stamp = shared->stamp;
            event = receiver.event();
            // The notice has already been consumed. A newer frame is
            // always checked before the next wait, even if this wakes early.
            WaitForSingleObject(event, 0);
        } else if (stream != GUID_NULL && receiver.fresh()) {
            event = receiver.event();
            if (MsgWaitForMultipleObjectsEx(1, &event, 12, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
                winrt::throw_last_error();
            if (display->visible && GetForegroundWindow() == game.hwnd) display->maintainOrder();
            continue;
        } else {
            if (!capture) {
                if (stream != GUID_NULL) puts("D3D11 stream stale or closed, returning to WGC + optical flow.");
                stream = {};
                pipe->resetShared();
                timing = {};
                display->hud.reset();
                comparison.restart();
                capture = std::make_unique<Capture>(gpu, game.hwnd);
                stats = lastFrame = Clock::now();
                frames = generated = geometric = optical = ai = repeats = fours = twos = 0;
            }
            event = capture->ready->get();
            const bool menu = display->pointer && display->pointer->shown();
            DWORD wake = MsgWaitForMultipleObjectsEx(1, &event, menu ? 5 : 32, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (wake == WAIT_FAILED) winrt::throw_last_error();
            if (wake != WAIT_OBJECT_0) {
                if (!menu && Clock::now() - lastFrame > 500ms) { display->hide(); timing = {}; }
                else if (display->visible && GetForegroundWindow() == game.hwnd) display->maintainOrder();
                if (!frames && !timing.last && Clock::now() - lastFrame > 10s)
                    throw std::runtime_error("No WGC frames. Try windowed mode and check capture permissions.");
                continue;
            }
            Frame frame = capture->next();
            if (!frame) continue;
            auto crop = clientCrop(game.hwnd, client, frame.ContentSize());
            if (!crop) {
                frame.Close();
                display->hide();
                timing = {};
                if (Clock::now() - lastFrame > 3s) throw std::runtime_error("Cannot locate client area. Use windowed mode.");
                continue;
            }
            stamp = frame.SystemRelativeTime().count();
            pipe->push(Capture::texture(frame).get(), *crop);
            frame.Close();
            // push() rotates two RGB textures. On a duplicate, current still
            // holds the last distinct image for the next interpolation pair.
            if (generate && timing.last && !compare.changed(*pipe)) {
                ++repeats;
                lastFrame = Clock::now();
                if (display->visible) {
                    if (stamp - timing.last >= 10000000 && GetForegroundWindow() == game.hwnd &&
                        display->hud.markIdle(rate))
                        display->present(*pipe,false,1,rate);
                    display->maintainOrder();
                }
                continue;
            }
        }
        lastFrame = Clock::now();
        const bool insert = generate && timing.accept(stamp);
        if (GetForegroundWindow() != game.hwnd) continue;
        try {
            pipe->prepareColor(insert);
        } catch (const std::exception& e) {
            fprintf(stderr,"QuickSR inference error: %s\n",e.what());
            stopQuick();
        }
        const double seconds = std::chrono::duration<double>(lastFrame.time_since_epoch()).count();
        display->hud.source(display->swap.get(), rate, seconds);
        const UINT sync = insert ? timing.syncInterval(rate,monitor.hz) : 1u;
        if (insert) {
            const auto path = pipe->prepareMotion(rate);
            if (hybrid && !pipe->hybrid) hybrid = comparison.active = false;
            const double period = timing.interval;
            // When locked to refresh, Present paces the queue. Waiting on the
            // WGC event here would allow duplicates to shorten a frame.
            const bool timed = sync == 1 && (rate == 2 || period * monitor.hz > 4.25);
            bool interrupted = false;
            for (unsigned i = 1; i < rate; ++i) {
                pipe->synthesize(path, float(i)/float(rate));
                if (hybrid && !pipe->hybrid) hybrid = comparison.active = false;
                display->present(*pipe, true, sync, rate);
                ++generated;
                if (path == MotionPath::Geometry) ++geometric;
                if (path == MotionPath::Nvofa) ++optical;
                if (path == MotionPath::Hybrid) {
                    if (2*i == rate) ++ai;
                    else if (pipe->hybrid) ++optical;
                }
                if (timed) {
                    auto due = lastFrame + std::chrono::duration<double>(period * double(i) / rate);
                    auto rest = std::chrono::duration_cast<std::chrono::milliseconds>(due - Clock::now());
                    if (rest.count() > 0) Sleep(DWORD(rest.count()));
                }
                if (GetForegroundWindow() != game.hwnd) { interrupted = true; break; }
            }
            if (interrupted) continue;
            if (rate == 4) ++fours;
            else ++twos;
        }
        display->present(*pipe, false, sync, rate);
        ++frames;
        if (comparison.active) comparison.sample(*display, *pipe, rate, quality, quick, hybrid, insert);
        double elapsed = std::chrono::duration<double>(Clock::now() - stats).count();
        if (elapsed >= 5) {
            printf("Source %.1f/s + generated %.1f/s = submitted %.1f/s\n",
                frames/elapsed, generated/elapsed, (frames+generated)/elapsed);
            stats = Clock::now();
            const auto& hud = display->hud.counters.values;
            if (hud.output >= 0)
                printf("HUD: input %.1f | %s %.1f | %ux\n",hud.input*.1,
                       hud.confirmed ? "displayed" : "submitted",hud.output*.1,hud.rate);
            if (generate)
                printf("Depth + MV: %d, NVOFA: %d, RIFE: %d, HLSL: %d | WGC repeats: %d | sync: %u\n",
                       geometric, optical, ai, generated-geometric-optical-ai, repeats, sync);
            if (generate)
                printf("Pairs: 4x=%d 2x=%d real-only=%d\n", fours, twos, frames-fours-twos);
            frames = generated = geometric = optical = ai = repeats = fours = twos = 0;
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    try {
        setvbuf(stdout, nullptr, _IONBF, 0);
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        if (argc == 2 && !strcmp(argv[1], "--test-hotkeys")) {
            DisplayHotkeys hotkeys;
            return 0;
        }
        Gpu gpu;
        gpu.ctx.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
        if (argc == 3 && !strcmp(argv[1], "--test-publisher")) return testPublisher(gpu, argv[2]);
        if (argc == 2 && !strcmp(argv[1], "--test-ipc")) { testIpc(gpu); return 0; }
        if (argc == 2 && !strcmp(argv[1], "--test-quick")) { testQuick(gpu); return 0; }
        if (argc == 2 && !strcmp(argv[1], "--test-hybrid")) { testQuick(gpu,true); return 0; }
        if (argc == 2 && (!strcmp(argv[1], "--test") || !strcmp(argv[1], "--test-nvofa"))) {
            testPacing(gpu);
            testFrameHud(gpu);
            testSampling(gpu);
            testHotkeys();
            bool strict = !strcmp(argv[1], "--test-nvofa");
            testPipeline(gpu, MotionBackend::Hlsl);
            testPipeline(gpu, MotionBackend::Auto, strict);
            if (strict) testPipeline(gpu, MotionBackend::Nvofa2x2, true);
            return 0;
        }
        if (!cap::GraphicsCaptureSession::IsSupported()) throw std::runtime_error("WGC unsupported.");
        if (argc == 2 && !strcmp(argv[1], "--test-window")) { testWindow(gpu); return 0; }
        const bool benchmark = argc == 6 && !strcmp(argv[5], "--compare");
        const bool compareQuick = argc == 6 && !strcmp(argv[5], "--compare-quick");
        const bool compareHybrid = argc == 6 && !strcmp(argv[5],"--compare-hybrid");
        const bool quick = compareHybrid || (argc == 6 && !strcmp(argv[5], "--quick"));
        if (argc < 3 || (argc > 5 && !benchmark && !compareQuick && !quick))
            throw std::runtime_error("Expected PID mode [Auto|NVOFA2x2|HLSL|Hybrid] [2|4] [--compare|--compare-quick|--compare-hybrid|--quick].");
        unsigned rate = 4;
        if (argc >= 5) {
            if (!strcmp(argv[4], "2")) rate = 2;
            else if (strcmp(argv[4], "4")) throw std::runtime_error("Frame multiplier must be 2 or 4.");
        }
        MotionBackend backend = MotionBackend::Auto;
        const bool hybrid = compareHybrid || (argc >= 4 && !_stricmp(argv[3],"Hybrid"));
        if (argc >= 4) {
            if (!_stricmp(argv[3], "HLSL")) backend = MotionBackend::Hlsl;
            else if (!_stricmp(argv[3], "NVOFA2x2")) backend = MotionBackend::Nvofa2x2;
            else if (_stricmp(argv[3], "Auto") && _stricmp(argv[3],"Hybrid")) throw std::runtime_error("Invalid motion backend.");
        }
        DWORD pid = std::stoul(argv[1]);
        bool both = !_stricmp(argv[2], "Both");
        bool scale = both || !_stricmp(argv[2], "Scale");
        bool generate = both || !_stricmp(argv[2], "FrameGen");
        if (!pid || !(scale || generate)) throw std::runtime_error("Invalid game PID or mode.");
        if ((benchmark || compareQuick || compareHybrid) && (!both || rate != 4)) throw std::runtime_error("Comparison requires Both and 4x.");
        if (hybrid && !generate) throw std::runtime_error("Hybrid requires frame generation");
        if (quick && !scale) throw std::runtime_error("QuickSR requires Both or Scale.");
        return run(gpu, Game{pid}, scale, generate, backend, rate, benchmark, compareQuick, quick, hybrid, compareHybrid);
    } catch (const winrt::hresult_error& e) {
        fprintf(stderr, "External display HRESULT 0x%08x: %s\n",
                unsigned(e.code().value), winrt::to_string(e.message()).c_str());
    } catch (const std::exception& e) {
        fprintf(stderr, "External display: %s\n", e.what());
    }
    return 1;
}
