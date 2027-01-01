#pragma once
#include "Renderer.h"
#include "CheckFrame.h"
#include <array>
#include <cstdint>

// A WGC event can be a compositor refresh of the last game image. Check
// before advancing the source clock. A single uint crosses back to the CPU.
class FrameChange {
    com_ptr<ID3D11ComputeShader> cs;
    com_ptr<ID3D11Buffer> result, staging;
    com_ptr<ID3D11UnorderedAccessView> flag;

    void init(Gpu& gpu) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = sizeof(UINT);
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        check_hresult(gpu.device->CreateBuffer(&d, nullptr, result.put()));
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_UINT;
        u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = 1;
        check_hresult(gpu.device->CreateUnorderedAccessView(result.get(), &u, flag.put()));
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check_hresult(gpu.device->CreateBuffer(&d, nullptr, staging.put()));
        check_hresult(gpu.device->CreateComputeShader(g_CheckFrame, sizeof(g_CheckFrame), nullptr, cs.put()));
    }

public:
    bool changed(const Pipeline& pipe) {
        Gpu& gpu = pipe.gpu;
        if (!cs) init(gpu);
        auto ctx = gpu.ctx.get();
        const UINT zero[4]{};
        ctx->ClearUnorderedAccessViewUint(flag.get(), zero);
        ID3D11ShaderResourceView* inputs[] = {pipe.current.srv.get(), pipe.previous.srv.get()};
        auto output = flag.get();
        ctx->CSSetShader(cs.get(), nullptr, 0);
        ctx->CSSetShaderResources(0, 2, inputs);
        ctx->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
        ctx->Dispatch((pipe.input.w + 63)/64, (pipe.input.h + 63)/64, 1);
        ID3D11ShaderResourceView* empty[2]{};
        output = nullptr;
        ctx->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
        ctx->CSSetShaderResources(0, 2, empty);
        ctx->CSSetShader(nullptr, nullptr, 0);
        ctx->CopyResource(staging.get(), result.get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check_hresult(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
        const bool different = *static_cast<const UINT*>(mapped.pData) != 0;
        ctx->Unmap(staging.get(), 0);
        return different;
    }
};

// Cadence controls *when* to present. Only the launch option and the
// user's hotkey control how many images to present per valid source pair.
struct Cadence {
    int64_t last = 0;
    double interval = 0;
    std::array<double, 12> samples{};
    size_t cursor = 0, count = 0;
    double total = 0;

    bool accept(int64_t stamp) {
        // Do not interpolate across an invalid time base or a long break.
        // Keep the chosen multiplier outside this resettable history.
        if (!last || stamp <= last || stamp - last > 800000) {
            *this = {};
            last = stamp;
            return false;
        }
        const double dt = double(stamp - last) * 1e-7;
        last = stamp;
        total += dt - samples[cursor];
        samples[cursor] = dt;
        cursor = (cursor + 1) % samples.size();
        count = std::min(count + 1, samples.size());
        interval = total / double(count);
        return true;
    }

    UINT syncInterval(unsigned rate, double hz) const {
        if (rate == 1 || count < 5) return 1;
        const double blanks = interval * hz / rate;
        const double n = std::round(blanks);
        const double tolerance = rate == 4 ? .08 : .12;
        return n >= 2 && n <= 4 && std::abs(blanks - n) <= tolerance ? UINT(n) : 1u;
    }
};
