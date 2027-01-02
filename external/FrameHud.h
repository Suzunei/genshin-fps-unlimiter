#pragma once
#include "Gpu.h"
#include "Sampling.h"
#include "HudCopy.h"
#include <array>
#include <cstdint>
#include <cwchar>
#include <stdexcept>

struct HudValues {
    int input = -1, output = -1; // tenths of a frame per second
    unsigned rate = 1;
    bool confirmed = false;
    Sampling sampling = Sampling::Native;
    bool quick = false;
    bool passthrough = false;
    bool hybrid = false;
    bool operator==(const HudValues&) const = default;
};

// One sample per quarter second, covering roughly the last second. A new
// source image counts once even when it produces three additional presents.
struct HudCounters {
    struct Sample {
        double time;
        UINT inputs, submitted, displayed;
        bool valid;
    };
    std::array<Sample, 5> samples{};
    size_t used = 0;
    UINT inputs = 0, submitted = 0;
    HudValues values{};

    bool due(double now) const { return !used || now - samples[used-1].time >= .25; }

    void sample(double now, bool valid, UINT displayed) {
        // The first query after creation can be disjoint. Start a fresh
        // window as soon as the driver supplies a usable baseline.
        if (used && (now <= samples[used-1].time || now - samples[used-1].time > 1.25 ||
                     (valid && !samples[used-1].valid))) {
            used = 0;
            values.input = values.output = -1;
            values.confirmed = false;
        }
        if (used == samples.size()) {
            for (size_t i=1; i<used; ++i) samples[i-1] = samples[i];
            --used;
        }
        samples[used++] = {now, inputs, submitted, displayed, valid};
        if (used < 2) return;
        const auto& first = samples.front();
        const double seconds = now - first.time;
        auto tenths = [&](UINT n) { return int(std::lround(10. * n / seconds)); };
        const UINT sent = submitted - first.submitted;
        const UINT shown = displayed - first.displayed;
        // A driver may return disjoint samples, a stuck zero or a reset
        // counter. A few queued images may have been submitted earlier.
        bool usable = shown && shown <= sent + 4;
        for (size_t i=0; i<used; ++i) {
            const auto& s = samples[i];
            if (!s.valid) usable = false;
            if (i) {
                const UINT d = s.displayed - samples[i-1].displayed;
                const UINT sentHere = s.submitted - samples[i-1].submitted;
                if (d > sentHere + 4 || (!d && sentHere > 4)) usable = false;
            }
        }
        values.input = tenths(inputs - first.inputs);
        values.confirmed = usable;
        values.output = tenths(usable ? shown : sent);
    }
};

class FrameHud {
    // The first 12 transparent pixels give the HUD its offset from the game.
    static constexpr int pad = 12, width = 286, height = 66;
    static constexpr Size extent{width+pad, height+pad};
    Texture texture;
    com_ptr<ID3D11PixelShader> shader;
    com_ptr<ID3D11BlendState> blend;
    bool idle = false;
    HudValues painted{-2,-2,0,false};
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ original = nullptr;
    HFONT label = nullptr, number = nullptr;
    UINT* pixels = nullptr;

    void init(Gpu& gpu) {
        texture = gpu.make(extent);
        check_hresult(gpu.device->CreatePixelShader(g_HudCopy, sizeof(g_HudCopy), nullptr, shader.put()));
        D3D11_BLEND_DESC desc{};
        auto& rt = desc.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        check_hresult(gpu.device->CreateBlendState(&desc,blend.put()));
        dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{};
        auto& b = bi.bmiHeader;
        b.biSize = sizeof(b);
        b.biWidth = LONG(extent.w);
        b.biHeight = -LONG(extent.h);
        b.biPlanes = 1;
        b.biBitCount = 32;
        void* bits = nullptr;
        bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        pixels = static_cast<UINT*>(bits);
        auto font = [](int size, const wchar_t* face) {
            return CreateFontW(-size,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,face);
        };
        label = font(14, L"Microsoft YaHei UI");
        number = font(26, L"Segoe UI Semibold");
        if (!dc || !bitmap || !pixels || !label || !number)
            throw std::runtime_error("HUD text resources unavailable");
        original = SelectObject(dc, bitmap);
        if (!original || original == HGDI_ERROR) throw std::runtime_error("HUD bitmap unavailable");
        SetBkMode(dc, TRANSPARENT);
    }

    void paint(Gpu& gpu, const HudValues& v) {
        constexpr UINT background = 0x00101825;
        std::fill_n(pixels,extent.w*extent.h,background);
        auto text = [&](const wchar_t* s, HFONT f, int left, int right, int top, int bottom, COLORREF color) {
            auto prior = SelectObject(dc,f);
            SetTextColor(dc,color);
            RECT r{pad+left,pad+top,pad+right,pad+bottom};
            DrawTextW(dc,s,-1,&r,DT_CENTER|DT_VCENTER|DT_NOPREFIX|DT_SINGLELINE);
            SelectObject(dc,prior);
        };
        auto cell = [&](int left, int right, const wchar_t* caption, int value, COLORREF tint) {
            wchar_t formatted[24]{};
            if (value < 0) wcscpy_s(formatted,L"—");
            else swprintf_s(formatted,L"%d.%d",value/10,value%10);
            text(caption,label,left,right,5,26,RGB(196,209,225));
            text(formatted,number,left,right,24,59,tint);
        };
        cell(1,101,L"原始 FPS",v.input,RGB(247,250,255));
        cell(102,207,(v.confirmed || v.output<0) ? L"显示 FPS" : L"提交 FPS",v.output,
             v.confirmed ? RGB(95,238,201) : RGB(255,202,117));
        const wchar_t* quality = v.quick ? L"QSR 1.5×" : v.passthrough ? L"原生 1:1" :
                                 v.sampling == Sampling::Native ? L"FSR 原生" :
                                 v.sampling == Sampling::QHD ? L"FSR 2K" : L"FSR 4K";
        text(quality,label,208,width-1,5,26,RGB(196,209,225));
        wchar_t rate[12]{};
        swprintf_s(rate,v.hybrid ? L"AI %u×" : L"%u×",v.rate);
        text(rate,number,208,width-1,24,59,v.rate==4 ? RGB(95,238,201) :
             v.rate==2 ? RGB(255,207,123) : RGB(247,250,255));
        GdiFlush();
        // GDI leaves the alpha byte undefined. Set the panel opacity and
        // rounded corners once per content change, never per generated frame.
        for (int y=0;y<height;y++) for (int x=0;x<width;x++) {
            auto& pixel = pixels[(y+pad)*extent.w+x+pad];
            int dx = std::max(0, 8-std::min(x,width-1-x));
            int dy = std::max(0, 8-std::min(y,height-1-y));
            if (dx*dx+dy*dy>72) {pixel=0;continue;}
            if ((x==101 || x==207) && y>=12 && y<height-12) pixel = 0x0037485c;
            pixel &= 0x00ffffff;
            pixel |= (pixel == background ? 0xd9000000u : 0xff000000u);
        }
        gpu.ctx->UpdateSubresource(texture.tex.get(),0,nullptr,pixels,extent.w*4,0);
        painted = v;
    }

public:
    HudCounters counters;
    FrameHud() = default;
    FrameHud(const FrameHud&) = delete;
    FrameHud& operator=(const FrameHud&) = delete;
    ~FrameHud() {
        if (dc && original && original != HGDI_ERROR) SelectObject(dc,original);
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        if (label) DeleteObject(label);
        if (number) DeleteObject(number);
    }

    void reset() { counters = {}; idle = false; }

    // Refresh once if the compositor keeps delivering the same image.
    // Never turn a static scene into a continuous stream of HUD-only frames.
    bool markIdle(unsigned rate) {
        if (idle && counters.values.rate == rate) return false;
        idle = true;
        counters.values = {0,0,rate,counters.values.confirmed};
        return true;
    }

    void source(IDXGISwapChain* swap, unsigned rate, double now) {
        if (idle) reset();
        counters.values.rate = rate;
        if (counters.due(now)) {
            DXGI_FRAME_STATISTICS stats{};
            bool valid = swap->GetFrameStatistics(&stats) == S_OK;
            counters.sample(now,valid,stats.PresentCount);
        }
        ++counters.inputs;
    }

    void draw(Gpu& gpu, ID3D11RenderTargetView* back) {
        if (!dc) init(gpu);
        if (painted != counters.values) paint(gpu,counters.values);
        gpu.ctx->OMSetBlendState(blend.get(),nullptr,0xffffffffu);
        gpu.draw(shader,back,extent,texture);
        gpu.ctx->OMSetBlendState(nullptr,nullptr,0xffffffffu);
    }
};
