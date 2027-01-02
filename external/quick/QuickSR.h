#pragma once
#include "../Gpu.h"
#include <memory>

#ifdef WITH_QUICKSR
#include <NvInferRuntime.h>
#include <cuda_d3d11_interop.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include "PackRgb.h"
#include "UnpackRgb.h"
#include "PackPair.h"
#include "RifeMidpoint.h"
#include "ReduceCenter.h"

// All resources belong to the external display device. CUDA only maps two
// dedicated GPU buffers. The captured surfaces never leave Direct3D.
class TensorPass {
    std::unique_ptr<nvinfer1::IRuntime> runtime;
    std::unique_ptr<nvinfer1::ICudaEngine> engine;
    std::unique_ptr<nvinfer1::IExecutionContext> context;
    com_ptr<ID3D11ComputeShader> pack;
    com_ptr<ID3D11Buffer> buffers[2];
    com_ptr<ID3D11UnorderedAccessView> inputView;
protected:
    com_ptr<ID3D11PixelShader> unpack;
    Texture tiles;
    cudaGraphicsResource* handles[2]{};
    cudaStream_t stream{};
    UINT bytes{};
    Size input{};

    struct Logger final : nvinfer1::ILogger {
        void log(Severity level, const char* msg) noexcept override {
            if (level <= Severity::kWARNING) fprintf(stderr,"TensorRT: %s\n",msg);
        }
    };
    // TensorRT shares this logger across runtimes. It must outlive either backend.
    inline static Logger logger;
    static void check(cudaError_t status) {
        if (status != cudaSuccess) throw std::runtime_error(cudaGetErrorString(status));
    }
    static std::filesystem::path directory() {
        wchar_t file[32768];
        auto n = GetModuleFileNameW(nullptr, file, DWORD(std::size(file)));
        if (!n || n == std::size(file)) winrt::throw_last_error();
        return std::filesystem::path(file).parent_path() / "quick";
    }
    static auto factory() {
        // Resolve only on demand. Keep the runtime loaded for the process,
        // even if the user changes backend or resizes the window repeatedly.
        static const auto entry = [] {
            auto module = LoadLibraryExW((directory()/L"nvinfer_10.dll").c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!module) throw std::runtime_error("Cannot load quick/nvinfer_10.dll");
            using Create = void* (*)(void*, int32_t) noexcept;
            auto fn = reinterpret_cast<Create>(GetProcAddress(module,"createInferRuntime_INTERNAL"));
            if (!fn) throw std::runtime_error("Invalid TensorRT runtime");
            return fn;
        }();
        return entry;
    }
    void validate(const char* name, nvinfer1::TensorIOMode role, UINT h, UINT w, int channels) {
        const auto d = engine->getTensorShape(name);
        if (engine->getTensorIOMode(name) != role ||
            engine->getTensorDataType(name) != nvinfer1::DataType::kHALF ||
            engine->getTensorFormat(name) != nvinfer1::TensorFormat::kLINEAR ||
            d.nbDims != 4 || d.d[0]!=1 || d.d[1]!=h || d.d[2]!=w || d.d[3]!=channels)
            throw std::runtime_error("Unexpected FP16 tensor layout");
    }
    void bind(int i, const char* name) {
        // CUDA mappings can yield a different GPU address on each frame.
        void* ptr{};
        size_t size{};
        check(cudaGraphicsResourceGetMappedPointer(&ptr,&size,handles[i]));
        if (size < bytes || !context->setTensorAddress(name,ptr))
            throw std::runtime_error("Cannot bind TensorRT buffer");
    }
public:
    ~TensorPass() {
        if (stream) cudaStreamSynchronize(stream);
        context.reset();
        for (auto h : handles) if (h) cudaGraphicsUnregisterResource(h);
        if (stream) cudaStreamDestroy(stream);
    }

protected:
    void create(Gpu& g, Size in, bool rife) {
        input = in;
        const auto file = std::string(rife ? "rife422-lite-" : "small15-") +
                          std::to_string(in.w) + "x" + std::to_string(in.h) + ".plan";
        std::ifstream f(directory()/file, std::ios::binary | std::ios::ate);
        if (!f || (in.w|in.h)%2 || in.w>4096 || in.h>4096)
            throw std::runtime_error("Build quick/" + file + " for this input first");
        auto length = f.tellg();
        if (length <= 0 || length > (64<<20)) throw std::runtime_error("Invalid TensorRT plan size");
        std::vector<char> plan(static_cast<size_t>(length));
        f.seekg(0);
        if (!f.read(plan.data(),length)) throw std::runtime_error("Cannot read TensorRT plan");

        com_ptr<IDXGIAdapter> adapter;
        check_hresult(g.dxgi->GetAdapter(adapter.put()));
        int ordinal{};
        check(cudaD3D11GetDevice(&ordinal,adapter.get()));
        check(cudaSetDevice(ordinal));
        check(cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking));
        runtime.reset(static_cast<nvinfer1::IRuntime*>(factory()(&logger,NV_TENSORRT_VERSION)));
        if (!runtime) throw std::runtime_error("Cannot start TensorRT");
        engine.reset(runtime->deserializeCudaEngine(plan.data(),plan.size()));
        if (!engine || engine->getNbIOTensors()!=2)
            throw std::runtime_error("Rebuild plan on this GPU and TensorRT version");
        validate(rife?"pair8":"rgb8",nvinfer1::TensorIOMode::kINPUT,in.h,in.w,8);
        if (rife) validate("fields8",nvinfer1::TensorIOMode::kOUTPUT,in.h,in.w,8);
        else validate("tiles32",nvinfer1::TensorIOMode::kOUTPUT,in.h/2,in.w/2,32);
        context.reset(engine->createExecutionContext());
        if (!context) throw std::runtime_error("Cannot create TensorRT execution context");

        check_hresult(g.device->CreateComputeShader(rife ? g_PackPair : g_PackRgb,
            rife ? sizeof(g_PackPair) : sizeof(g_PackRgb),nullptr,pack.put()));
        check_hresult(g.device->CreatePixelShader(rife ? g_RifeMidpoint : g_UnpackRgb,
            rife ? sizeof(g_RifeMidpoint) : sizeof(g_UnpackRgb),nullptr,unpack.put()));
        bytes = in.w*in.h*16;
        for (int i=0;i<2;++i) {
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = bytes;
            d.BindFlags = i ? D3D11_BIND_SHADER_RESOURCE : D3D11_BIND_UNORDERED_ACCESS;
            check_hresult(g.device->CreateBuffer(&d,nullptr,buffers[i].put()));
            check(cudaGraphicsD3D11RegisterResource(&handles[i], buffers[i].get(), cudaGraphicsRegisterFlagsNone));
        }
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32G32B32A32_UINT;
        u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = bytes/16;
        check_hresult(g.device->CreateUnorderedAccessView(buffers[0].get(),&u,inputView.put()));
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = u.Format;
        v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        v.Buffer.NumElements = bytes/16;
        check_hresult(g.device->CreateShaderResourceView(buffers[1].get(),&v,tiles.srv.put()));
        printf("%s | TensorRT FP16 | CUDA %d | %s\n",
               rife?"RIFE 4.22 Lite":"QuickSRNet Small 1.5x",ordinal,file.c_str());
    }

    void infer(Gpu& g, const Texture& original, const Texture& next = {}) {
        const bool rife = bool(next.srv);
        ID3D11ShaderResourceView* srv[]{original.srv.get(),next.srv.get()};
        auto uav = inputView.get();
        g.ctx->CSSetShader(pack.get(),nullptr,0);
        g.ctx->CSSetShaderResources(0,2,srv);
        auto sampler = g.sampler.get();
        if (rife) g.ctx->CSSetSamplers(0,1,&sampler);
        g.ctx->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
        g.ctx->Dispatch((input.w+15)/16,(input.h+15)/16,1);
        srv[0] = srv[1] = nullptr;
        uav = nullptr;
        g.ctx->CSSetShaderResources(0,2,srv);
        g.ctx->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
        g.ctx->CSSetShader(nullptr,nullptr,0);

        check(cudaGraphicsMapResources(2,handles,stream));
        try {
            bind(0,rife?"pair8":"rgb8");
            bind(1,rife?"fields8":"tiles32");
            if (!context->enqueueV3(stream)) throw std::runtime_error("TensorRT enqueue failed");
        } catch (...) {
            cudaGraphicsUnmapResources(2,handles,stream);
            throw;
        }
        check(cudaGraphicsUnmapResources(2,handles,stream));
    }
};

struct Rife : TensorPass {
    com_ptr<ID3D11PixelShader> reduce;
    void open(Gpu& g) {
        create(g,{512,288},true);
        check_hresult(g.device->CreatePixelShader(g_ReduceCenter,sizeof(g_ReduceCenter),nullptr,reduce.put()));
    }
    void run(Gpu& g,const Texture& a,const Texture& b,const Texture& left,const Texture& right,
             const Texture& target,Size size) {
        infer(g,a,b);
        g.draw(unpack,target.rtv.get(),size,left,right,tiles);
    }
};
struct QuickSR : TensorPass {
    void open(Gpu& g, Size in) { create(g,in,false); }
    void run(Gpu& g, const Texture& original, const Texture& high) {
        infer(g,original);
        g.draw(unpack,high.rtv.get(),{input.w*3/2,input.h*3/2},{},tiles);
    }
};
#else
struct Rife {
    com_ptr<ID3D11PixelShader> reduce;
    void open(Gpu&) { throw std::runtime_error("Build with TensorRT to enable RIFE"); }
    void run(Gpu&,const Texture&,const Texture&,const Texture&,const Texture&,const Texture&,Size) {}
};
struct QuickSR {
    void open(Gpu&, Size) { throw std::runtime_error("Run external/quick/Setup.ps1 to enable QuickSR"); }
    void run(Gpu&, const Texture&, const Texture&) {}
};
#endif
