#pragma once
#include "Gpu.h"
#include <dcomp.h>
#include <magnification.h>
#include <vector>
#pragma comment(lib, "Magnification.lib")

// The real mouse stays in the source client. Only its visible hotspot moves
// to the corresponding pixel in the presentation viewport, including bars.
inline POINT menuPosition(POINT screen, RECT client, RECT viewport) {
    auto axis = [](LONG pos, LONG a, LONG b, LONG start, LONG end) {
        return start + MulDiv(pos - a, end - start - 1, b - a - 1);
    };
    return {axis(screen.x, client.left, client.right, viewport.left, viewport.right),
            axis(screen.y, client.top, client.bottom, viewport.top, viewport.bottom)};
}

// Separate composition visual: moving the pointer does not present a game
// frame, affect FPS statistics, or require another non-duplicate WGC frame.
class PointerLayer {
    Gpu& gpu;
    IDCompositionDevice* composition;
    IDCompositionVisual* root;
    com_ptr<IDCompositionVisual> icon;
    HCURSOR shape{};
    POINT hot{}, position{};
    bool attached = false;

    void upload(HCURSOR cursor) {
        ICONINFO info{};
        winrt::check_bool(GetIconInfo(cursor, &info));
        BITMAP bmp{};
        auto ok = GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof(bmp), &bmp);
        if (info.hbmColor) DeleteObject(info.hbmColor);
        if (info.hbmMask) DeleteObject(info.hbmMask);
        const LONG w = bmp.bmWidth, h = bmp.bmHeight / (info.hbmColor ? 1 : 2);
        if (!ok || w < 1 || h < 1 || w > 1024 || h > 1024)
            throw std::runtime_error("Invalid cursor bitmap");

        // Draw on black and white to recover premultiplied BGRA for both
        // alpha cursors and legacy AND/XOR masks. Do this only on shape changes.
        const size_t count = size_t(w) * h;
        std::vector<UINT> pixels(count);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h * 2;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ saved = dc && bitmap ? SelectObject(dc, bitmap) : nullptr;
        bool drawn = false;
        if (saved && saved != HGDI_ERROR && bits) {
            auto data = static_cast<UINT*>(bits);
            std::fill_n(data, count, 0xff000000u);
            std::fill_n(data + count, count, 0xffffffffu);
            drawn = DrawIconEx(dc, 0, 0, cursor, w, h, 0, nullptr, DI_NORMAL) &&
                    DrawIconEx(dc, 0, h, cursor, w, h, 0, nullptr, DI_NORMAL);
            GdiFlush();
            for (size_t i = 0; i < count; ++i) {
                const int delta = int(data[i+count] & 255) - int(data[i] & 255);
                pixels[i] = (data[i] & 0xffffff) | (UINT(255 - std::max(0, delta)) << 24);
            }
            SelectObject(dc, saved);
        }
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        if (!drawn) throw std::runtime_error("Cannot draw cursor");

        com_ptr<IDXGIAdapter> adapter;
        com_ptr<IDXGIFactory2> factory;
        check_hresult(gpu.dxgi->GetAdapter(adapter.put()));
        check_hresult(adapter->GetParent(IID_PPV_ARGS(factory.put())));
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = UINT(w);
        d.Height = UINT(h);
        d.Format = bgra;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        com_ptr<IDXGISwapChain1> image;
        check_hresult(factory->CreateSwapChainForComposition(gpu.device.get(), &d, nullptr, image.put()));
        com_ptr<ID3D11Texture2D> tex;
        check_hresult(image->GetBuffer(0, IID_PPV_ARGS(tex.put())));
        gpu.ctx->UpdateSubresource(tex.get(), 0, nullptr, pixels.data(), UINT(w)*4, 0);
        check_hresult(image->Present(0, 0));
        if (!icon) check_hresult(composition->CreateVisual(icon.put()));
        check_hresult(icon->SetContent(image.get()));
        hot = {LONG(info.xHotspot), LONG(info.yHotspot)};
        shape = cursor;
    }

public:
    PointerLayer(Gpu& g, IDCompositionDevice* device, IDCompositionVisual* visual)
        : gpu(g), composition(device), root(visual) {}
    PointerLayer(const PointerLayer&) = delete;
    ~PointerLayer() { clear(); }

    void move(HCURSOR cursor, POINT pt) {
        if (attached && cursor == shape && position.x == pt.x && position.y == pt.y) return;
        if (cursor != shape) upload(cursor);
        check_hresult(icon->SetOffsetX(float(pt.x - hot.x)));
        check_hresult(icon->SetOffsetY(float(pt.y - hot.y)));
        if (!attached) {
            check_hresult(root->AddVisual(icon.get(), TRUE, nullptr));
            attached = true;
        }
        check_hresult(composition->Commit());
        position = pt;
    }

    void clear() noexcept {
        if (attached) {
            root->RemoveVisual(icon.get());
            composition->Commit();
            attached = false;
        }
    }
};

// Only the foreground, enlarged client can own a mapped pointer. The actual
// click goes straight to the game through the transparent display window.
class MenuPointer {
    PointerLayer layer;
    HWND source;
    RECT viewport;
    RECT clip{};
    bool initialized = false, hidden = false, active = false, failed = false;
    bool canHide = true;
    UINT originals = 0, generated = 0;

    void releaseClip() noexcept {
        if (IsRectEmpty(&clip)) return;
        RECT now{};
        if (GetClipCursor(&now) && EqualRect(&now, &clip)) ClipCursor(nullptr);
        clip = {};
    }

    void confine(const RECT& client) noexcept {
        if (!IsRectEmpty(&clip) && !EqualRect(&clip, &client)) releaseClip();
        if (!IsRectEmpty(&clip)) return;
        RECT prior{};
        // Respect restrictions already applied by the game or another app.
        LONG x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        RECT desktop{x, y, x+GetSystemMetrics(SM_CXVIRTUALSCREEN), y+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        if (GetClipCursor(&prior) && EqualRect(&prior, &desktop) &&
            GetForegroundWindow() == source && ClipCursor(&client)) clip = client;
    }

public:
    MenuPointer(Gpu& gpu, IDCompositionDevice* device, IDCompositionVisual* root, HWND hwnd, RECT area)
        : layer(gpu, device, root), source(hwnd), viewport(area) {}
    MenuPointer(const MenuPointer&) = delete;
    ~MenuPointer() {
        reset();
        if (initialized) MagUninitialize();
    }

    void reset() noexcept {
        releaseClip();
        if (hidden) {
            MagShowSystemCursor(TRUE);
            hidden = false;
        }
        layer.clear();
        if (active) printf("Menu cursor off. While visible: %u original + %u generated presents.\n",
                           originals, generated);
        active = false;
    }

    bool shown() const { return active; }

    void countPresent(bool intermediate) noexcept {
        if (active) ++(intermediate ? generated : originals);
    }

    void update(RECT client) noexcept {
        if (failed) return;
        CURSORINFO ci{sizeof(ci)};
        if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor ||
            !PtInRect(&client, ci.ptScreenPos) || GetForegroundWindow() != source) {
            if (active) reset();
            return;
        }
        try {
            layer.move(ci.hCursor, menuPosition(ci.ptScreenPos, client, viewport));
        } catch (...) {
            reset();
            failed = true;
            puts("Menu cursor graphics unavailable. Keeping the native pointer and presentation.");
            return;
        }
        if (active) {
            if (!EqualRect(&clip, &client)) confine(client);
            return;
        }
        if (canHide && !initialized) initialized = MagInitialize() != FALSE;
        if (GetForegroundWindow() != source) { reset(); return; }
        originals = generated = 0;
        active = true;
        // Only suppress the OS image once the replacement is committed.
        // Keep the real cursor visible if the magnification service is absent.
        if (canHide && initialized && MagShowSystemCursor(FALSE)) {
            CURSORINFO after{sizeof(after)};
            if (GetCursorInfo(&after) && (after.flags & CURSOR_SHOWING)) hidden = true;
            else {
                MagShowSystemCursor(TRUE);
                canHide = false;
            }
        }
        confine(client);
        printf("Menu cursor on: %s. Scaling and frame generation unchanged.\n",
               hidden ? "mapped" : "mapped + native");
    }
};
