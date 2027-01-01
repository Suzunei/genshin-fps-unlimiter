#pragma once
#include "Gpu.h"
#include "FlowLuma.h"
#include "DecodeFlow.h"
#include "OpticalMidpoint.h"
#include "nvof/nvOpticalFlowD3D11.h"
#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// Register once per capture size. Keep independent, single-mip luma surfaces
// with fixed roles even as the two BGRA capture textures swap every frame.
struct NvFlow {
    HMODULE module{};
    NV_OF_D3D11_API_FUNCTION_LIST api{};
    NvOFHandle session{};
    enum Buffer { Input0, Input1, Forward, Backward, CostA, CostB, Count };
    std::array<NvOFGPUBufferHandle, Count> handles{};
    Texture lumaA, lumaB;
    Texture forward, backward, costA, costB;
    com_ptr<ID3D11PixelShader> luma, decode, interpolate;
    Size field{};
    UINT grid{};

    NvFlow() = default;
    NvFlow(const NvFlow&) = delete;
    ~NvFlow() {
        for (auto h : handles) if (h) api.nvOFUnregisterResourceD3D11(h);
        if (session) api.nvOFDestroy(session);
        if (module) FreeLibrary(module);
    }

    void check(NV_OF_STATUS status, const char* operation) const {
        if (status == NV_OF_SUCCESS) return;
        char info[512]{};
        uint32_t n = sizeof(info) - 1;
        if (session && api.nvOFGetLastError) api.nvOFGetLastError(session, info, &n);
        throw std::runtime_error(std::string(operation) + " status " + std::to_string(status) + " " + info);
    }

    void checkFormat(NV_OF_BUFFER_USAGE usage, DXGI_FORMAT wanted) const {
        uint32_t count = 0;
        check(api.nvOFGetSurfaceFormatCountD3D11(session, usage, NV_OF_MODE_OPTICALFLOW, &count), "format count");
        if (!count) throw std::runtime_error("empty NVOFA format list");
        std::vector<DXGI_FORMAT> formats(count);
        check(api.nvOFGetSurfaceFormatD3D11(session, usage, NV_OF_MODE_OPTICALFLOW, formats.data()), "formats");
        if (std::find(formats.begin(), formats.end(), wanted) == formats.end())
            throw std::runtime_error("unsupported NVOFA surface format " + std::to_string(wanted));
    }

    void open(Gpu& gpu, Size size, bool fine) {
        module = LoadLibraryExW(L"nvofapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) throw std::runtime_error("NVIDIA optical flow driver not found");
        auto entry = GetProcAddress(module, "NvOFAPICreateInstanceD3D11");
        if (!entry) throw std::runtime_error("no NVOFA D3D11 interface");
        decltype(&NvOFAPICreateInstanceD3D11) create;
        static_assert(sizeof(entry) == sizeof(create));
        std::memcpy(&create, &entry, sizeof(create));
        check(create(NV_OF_API_VERSION, &api), "NVOF API 5.0");
        check(api.nvCreateOpticalFlowD3D11(gpu.device.get(), gpu.ctx.get(), &session), "open D3D11");
        checkFormat(NV_OF_BUFFER_USAGE_INPUT, DXGI_FORMAT_R8_UNORM);
        checkFormat(NV_OF_BUFFER_USAGE_OUTPUT, DXGI_FORMAT_R16G16_SINT);
        checkFormat(NV_OF_BUFFER_USAGE_COST, DXGI_FORMAT_R8_UINT);
        uint32_t n = 0;
        constexpr auto cap = NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES;
        check(api.nvOFGetCaps(session, cap, nullptr, &n), "grid count");
        if (!n) throw std::runtime_error("no supported vector grid");
        std::vector<uint32_t> grids(n);
        check(api.nvOFGetCaps(session, cap, grids.data(), &n), "grid sizes");
        // Ampere handles 4x4 much faster. Keep the denser grid opt-in.
        for (UINT option : {fine ? 2u : 4u, fine ? 4u : 2u, 1u}) {
            if (std::find(grids.begin(), grids.end(), option) != grids.end()) { grid = option; break; }
        }
        if (!grid) throw std::runtime_error("no compatible vector grid");

        NV_OF_INIT_PARAMS init{};
        init.width = size.w;
        init.height = size.h;
        init.outGridSize = static_cast<NV_OF_OUTPUT_VECTOR_GRID_SIZE>(grid);
        init.mode = NV_OF_MODE_OPTICALFLOW;
        init.perfLevel = NV_OF_PERF_LEVEL_FAST;
        init.enableOutputCost = NV_OF_TRUE;
        init.predDirection = NV_OF_PRED_DIRECTION_BOTH;
        init.inputBufferFormat = NV_OF_BUFFER_FORMAT_GRAYSCALE8;
        check(api.nvOFInit(session, &init), "init bidirectional flow");
        check_hresult(gpu.device->CreatePixelShader(g_FlowLuma, sizeof(g_FlowLuma), nullptr, luma.put()));
        check_hresult(gpu.device->CreatePixelShader(g_DecodeFlow, sizeof(g_DecodeFlow), nullptr, decode.put()));
        check_hresult(gpu.device->CreatePixelShader(g_OpticalMidpoint, sizeof(g_OpticalMidpoint), nullptr, interpolate.put()));
        field = {(size.w + grid - 1) / grid, (size.h + grid - 1) / grid};
        forward = gpu.make(field, DXGI_FORMAT_R16G16_SINT);
        backward = gpu.make(field, DXGI_FORMAT_R16G16_SINT);
        costA = gpu.make(field, DXGI_FORMAT_R8_UINT);
        costB = gpu.make(field, DXGI_FORMAT_R8_UINT);
        lumaA = gpu.make(size, DXGI_FORMAT_R8_UNORM);
        lumaB = gpu.make(size, DXGI_FORMAT_R8_UNORM);
        auto bind = [&](Buffer slot, const Texture& t) {
            check(api.nvOFRegisterResourceD3D11(session, t.tex.get(), &handles[slot]), "register D3D11 texture");
        };
        bind(Input0, lumaA); bind(Input1, lumaB);
        bind(Forward, forward); bind(Backward, backward);
        bind(CostA, costA); bind(CostB, costB);
    }

    void execute(Gpu& gpu, Size size, const Texture& previous, const Texture& current) const {
        gpu.draw(luma, lumaA.rtv.get(), size, previous);
        gpu.draw(luma, lumaB.rtv.get(), size, current);
        NV_OF_EXECUTE_INPUT_PARAMS in{};
        in.inputFrame = handles[Input0];     // A
        in.referenceFrame = handles[Input1]; // B
        // Pairs can be discontinuous after Alt+Tab, skipped insertions or scene changes.
        in.disableTemporalHints = NV_OF_TRUE;
        NV_OF_EXECUTE_OUTPUT_PARAMS out{};
        out.outputBuffer = handles[Forward];     // A -> B
        out.bwdOutputBuffer = handles[Backward]; // B -> A
        out.outputCostBuffer = handles[CostA];
        out.bwdOutputCostBuffer = handles[CostB];
        check(api.nvOFExecute(session, &in, &out), "execute bidirectional flow");
    }
};
