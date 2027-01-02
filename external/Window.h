#pragma once
#include "Renderer.h"
#include "FrameHud.h"
#include "MenuPointer.h"
#include <d3d11_4.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <memory>
#include <optional>

namespace cap = winrt::Windows::Graphics::Capture;
namespace direct = winrt::Windows::Graphics::DirectX;
using Frame = cap::Direct3D11CaptureFrame;
using SurfaceAccess = ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
using winrt::check_bool;
using winrt::Windows::Graphics::SizeInt32;
inline Size extent(RECT r) { return {UINT(r.right-r.left), UINT(r.bottom-r.top)}; }

struct Capture {
    static constexpr auto format = direct::DirectXPixelFormat::B8G8R8A8UIntNormalized;
    direct::Direct3D11::IDirect3DDevice device{nullptr};
    cap::GraphicsCaptureItem item{nullptr};
    cap::Direct3D11CaptureFramePool pool{nullptr};
    cap::GraphicsCaptureSession session{nullptr};
    SizeInt32 size{};
    // The callback can finish on a WGC worker thread after Close. Keep its event alive.
    std::shared_ptr<winrt::handle> ready = std::make_shared<winrt::handle>(
        CreateEventW(nullptr, TRUE, FALSE, nullptr));

    Capture(Gpu& gpu, HWND hwnd) {
        if (!*ready) winrt::throw_last_error();
        com_ptr<::IInspectable> inspectable;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(gpu.dxgi.get(), inspectable.put()));
        device = inspectable.as<direct::Direct3D11::IDirect3DDevice>();
        auto factory = winrt::get_activation_factory<cap::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        check_hresult(factory->CreateForWindow(hwnd, winrt::guid_of<cap::GraphicsCaptureItem>(),
                                              winrt::put_abi(item)));
        size = item.Size();
        pool = cap::Direct3D11CaptureFramePool::CreateFreeThreaded(device, format, 3, size);
        session = pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        pool.FrameArrived([signal=ready](auto const&, auto const&) noexcept { SetEvent(signal->get()); });
        session.StartCapture();
    }
    ~Capture() {
        try { session.Close(); pool.Close(); } catch (winrt::hresult_error const&) {}
    }
    Frame next() {
        ResetEvent(ready->get());
        Frame frame{nullptr};
        for (int i=0; i<3; ++i) {
            auto newer = pool.TryGetNextFrame();
            if (!newer) break;
            if (frame) frame.Close();
            frame = std::move(newer);
        }
        if (frame && frame.ContentSize() != size) {
            auto changed = frame.ContentSize();
            frame.Close();
            if (changed.Width > 0 && changed.Height > 0) {
                size = changed;
                pool.Recreate(device, format, 3, size);
            }
            return nullptr;
        }
        return frame;
    }
    static com_ptr<ID3D11Texture2D> texture(const Frame& frame) {
        auto surface = frame.Surface().as<SurfaceAccess>();
        com_ptr<ID3D11Texture2D> source;
        check_hresult(surface->GetInterface(IID_PPV_ARGS(source.put())));
        return source;
    }
};

struct Window {
    HWND hwnd{};
    Window(RECT r, bool overlay) {
        DWORD flags = overlay ? WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT |
            WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP : WS_EX_APPWINDOW;
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = DefWindowProcW;
        wc.lpszClassName = L"GenshinExternalDisplay";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) winrt::throw_last_error();
        DWORD style = overlay ? WS_POPUP : WS_OVERLAPPEDWINDOW;
        if (!overlay) check_bool(AdjustWindowRectExForDpi(&r, style, FALSE, flags, GetDpiForSystem()));
        hwnd = CreateWindowExW(flags, wc.lpszClassName, L"External Display", style, r.left, r.top,
            r.right-r.left, r.bottom-r.top, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd) winrt::throw_last_error();
    }
    Window(const Window&) = delete;
    ~Window() { DestroyWindow(hwnd); }
    void show() {
        constexpr UINT flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
        if (!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST))
            check_bool(SetWindowPos(hwnd, HWND_TOPMOST, 0,0,0,0, flags));
        // TOPMOST selects the band. TOP moves an already topmost window to its front.
        check_bool(SetWindowPos(hwnd, HWND_TOP, 0,0,0,0, flags | SWP_SHOWWINDOW));
    }
};

// EnumWindows visits top-level windows from front to back. Stop at the first
// of the pair so unrelated topmost windows (notifications, IME, etc.) stay alone.
inline bool sourceInFront(HWND source, HWND overlay) {
    struct Pair { HWND source, overlay; bool covered; } pair{source, overlay, false};
    EnumWindows([](HWND w, LPARAM data) -> BOOL {
        auto& p = *reinterpret_cast<Pair*>(data);
        if (w == p.overlay) return FALSE;
        if (w != p.source) return TRUE;
        p.covered = true;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&pair));
    return pair.covered;
}

struct Display {
    Window window;
    HWND source;
    ULONGLONG nextOrderCheck = 0;
    com_ptr<IDXGISwapChain1> swap;
    com_ptr<IDCompositionDevice> composition;
    com_ptr<IDCompositionTarget> target;
    com_ptr<IDCompositionVisual> visual;
    com_ptr<ID3D11RenderTargetView> back;
    bool visible = false;
    UINT queueLimit = 0;
    FrameHud hud;
    std::optional<MenuPointer> pointer;
    RECT pointerClient{};

    Display(Gpu& gpu, RECT bounds, HWND game) : window(bounds, true), source(game) {
        check_bool(SetLayeredWindowAttributes(window.hwnd, 0, 255, LWA_ALPHA));
        com_ptr<IDXGIAdapter> adapter;
        com_ptr<IDXGIFactory2> factory;
        check_hresult(gpu.dxgi->GetAdapter(adapter.put()));
        check_hresult(adapter->GetParent(IID_PPV_ARGS(factory.put())));
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = extent(bounds).w; d.Height = extent(bounds).h;
        d.Format = bgra;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        // A spare back buffer lets 4x start work on the next original
        // while the last synthesized image is waiting for scanout.
        d.BufferCount = 3;
        d.SampleDesc.Count = 1;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        check_hresult(factory->CreateSwapChainForComposition(gpu.device.get(), &d, nullptr, swap.put()));
        check_hresult(DCompositionCreateDevice(gpu.dxgi.get(), IID_PPV_ARGS(composition.put())));
        check_hresult(composition->CreateTargetForHwnd(window.hwnd, TRUE, target.put()));
        check_hresult(composition->CreateVisual(visual.put()));
        check_hresult(visual->SetContent(swap.get()));
        check_hresult(target->SetRoot(visual.get()));
        check_hresult(composition->Commit());
        com_ptr<ID3D11Texture2D> tex;
        check_hresult(swap->GetBuffer(0, IID_PPV_ARGS(tex.put())));
        check_hresult(gpu.device->CreateRenderTargetView(tex.get(), nullptr, back.put()));
    }
    void maintainOrder() {
        const auto now = GetTickCount64();
        if (visible && now < nextOrderCheck) return;
        nextOrderCheck = now + 50;
        if (!visible || !IsWindowVisible(window.hwnd) ||
            !(GetWindowLongPtrW(window.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
            sourceInFront(source, window.hwnd)) {
            window.show();
            visible = true;
        }
    }
    void present(Pipeline& p, bool intermediate, UINT sync = 1, unsigned rate = 1) {
        // Adjust queue latency when the user switches multipliers.
        const UINT limit = rate == 4 ? 2u : 1u;
        if (limit != queueLimit) {
            check_hresult(p.gpu.dxgi->SetMaximumFrameLatency(limit));
            queueLimit = limit;
        }
        p.render(back.get(), intermediate);
        hud.counters.values.sampling = p.raster == p.area ? Sampling::Native : p.sampling;
        hud.counters.values.quick = bool(p.sr);
        hud.counters.values.passthrough = !p.scale;
        hud.counters.values.hybrid = bool(p.hybrid) && !p.geometryPair;
        hud.draw(p.gpu,back.get());
        HRESULT result = swap->Present(sync, 0);
        check_hresult(result);
        if (result == S_OK) ++hud.counters.submitted;
        maintainOrder();
        if (pointer) {
            pointer->update(pointerClient);
            if (result == S_OK) pointer->countPresent(intermediate);
        }
    }
    void hide() {
        if (pointer) pointer->reset();
        hud.reset();
        if (visible) { ShowWindow(window.hwnd, SW_HIDE); visible = false; }
    }
};

// A WGC frame usually includes the non-client area inside the DWM frame.
// Some window styles return just the client area or the full Win32 bounds.
inline std::optional<D3D11_BOX> clientCrop(HWND hwnd, RECT client, SizeInt32 frame) {
    RECT outer{};
    if (extent(client) == Size{UINT(frame.Width),UINT(frame.Height)}) outer = client;
    else if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outer, sizeof(outer))) ||
             extent(outer) != Size{UINT(frame.Width),UINT(frame.Height)}) {
        if (!GetWindowRect(hwnd, &outer)) return {};
    }
    OffsetRect(&client, -outer.left, -outer.top);
    if (client.left < 0 || client.top < 0 || client.right > frame.Width || client.bottom > frame.Height)
        return {};
    return D3D11_BOX{UINT(client.left), UINT(client.top), 0, UINT(client.right), UINT(client.bottom), 1};
}

inline RECT screenClient(HWND hwnd) {
    RECT client{};
    if (GetClientRect(hwnd, &client))
        MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&client), 2);
    return client;
}

inline bool messages(bool& enabled, unsigned* multiplier = nullptr, Sampling* sampling = nullptr,
                     bool* quick = nullptr, bool* hybrid = nullptr) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT || (msg.message == WM_HOTKEY && msg.wParam == 2)) return false;
        if (msg.message == WM_HOTKEY && msg.wParam == 1) {
            enabled = !enabled;
            puts(enabled ? "Resumed." : "Paused.");
        } else if (msg.message == WM_HOTKEY && msg.wParam == 3 && multiplier && *multiplier != 1) {
            *multiplier = *multiplier == 4 ? 2u : 4u;
            printf("Manual multiplier: %ux\n", *multiplier);
        } else if (msg.message == WM_HOTKEY && msg.wParam == 4 && sampling) {
            if (quick && *quick) puts("QuickSRNet 使用固定 1.5x。切回 FSR 1 后可调整超采样。");
            else *sampling = nextSampling(*sampling);
        } else if (msg.message == WM_HOTKEY && msg.wParam == 5 && quick) {
            *quick = !*quick;
        } else if (msg.message == WM_HOTKEY && msg.wParam == 6 && hybrid) {
            *hybrid = !*hybrid;
        } else DispatchMessageW(&msg);
    }
    return true;
}
