#pragma once
#include "../CameraInputs.h"
#include "../DepthMotionLayer.h"
#include "ReprojectVS.h"
#include "ReprojectPS.h"
#include <winrt/base.h>

namespace dx11capture::native_detail {
using Microsoft::WRL::ComPtr;

struct CameraBinding {
    UINT slot = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    UINT row = 0;
    bool columnMajor = false;
    explicit operator bool() const { return slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; }
};
inline constexpr GUID cameraKey{0xf9c2b586,0x5981,0x4de2,{0x96,0x9f,0x42,0x78,0xe7,0x76,0x56,0x9a}};

inline CameraBinding cameraBinding(ID3D11DeviceChild* shader) {
    CameraBinding b;
    UINT size = sizeof(b);
    if (shader && shader->GetPrivateData(cameraKey,&size,&b) == S_OK && size == sizeof(b)) return b;
    return {};
}

// Only a world-to-clip matrix qualifies. Object transforms or a projection
// by itself cannot recover the camera's motion.
inline void inspectCamera(ID3D11DeviceChild* shader, const void* code, SIZE_T size) {
    if (!shader || !code || !size) return;
    constexpr const char* names[]{"unity_MatrixVP","_ViewProjection","ViewProjection",
                                  "ViewProjectionMatrix","_ViewProjMatrix"};
    auto begin = static_cast<const char*>(code);
    if (std::none_of(std::begin(names),std::end(names),[&](const char* name) {
        return std::search(begin,begin+size,name,name+std::strlen(name)+1) != begin+size;
    })) return;
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(code,size,IID_PPV_ARGS(&reflection)))) return;
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection->GetDesc(&desc))) return;
    CameraBinding camera;
    for (UINT i=0; i<desc.ConstantBuffers; ++i) {
        auto cb = reflection->GetConstantBufferByIndex(i);
        D3D11_SHADER_BUFFER_DESC d{};
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (!cb || FAILED(cb->GetDesc(&d)) || d.Type != D3D_CT_CBUFFER ||
            FAILED(reflection->GetResourceBindingDescByName(d.Name,&binding)) ||
            binding.Type != D3D_SIT_CBUFFER || binding.BindCount != 1) continue;
        for (auto name : names) {
            auto variable = cb->GetVariableByName(name);
            D3D11_SHADER_VARIABLE_DESC v{};
            D3D11_SHADER_TYPE_DESC type{};
            if (!variable || FAILED(variable->GetDesc(&v)) || !(v.uFlags & D3D_SVF_USED) ||
                (v.StartOffset%16) || v.Size!=64 || FAILED(variable->GetType()->GetDesc(&type)) ||
                type.Type!=D3D_SVT_FLOAT || type.Rows!=4 || type.Columns!=4 || type.Elements ||
                (type.Class!=D3D_SVC_MATRIX_COLUMNS && type.Class!=D3D_SVC_MATRIX_ROWS)) continue;
            if (camera) return; // ambiguous bindings
            camera = {binding.BindPoint, v.StartOffset/16, type.Class==D3D_SVC_MATRIX_COLUMNS};
        }
    }
    if (camera) shader->SetPrivateData(cameraKey,sizeof(camera),&camera);
}

class CameraMotion {
    struct Snapshot {
        ComPtr<ID3D11Buffer> data;
        ComPtr<ID3D11ShaderResourceView> view;
        UINT bytes = 0, row = 0, transpose = 0;
        float jitterX = 0, jitterY = 0;
        bool ready = false;
    } now, previous;
    struct Params {
        UINT row, oldRow, transpose, oldTranspose;
        float width,height,jitterX,jitterY;
    };
    static_assert(sizeof(Params)==32);
    ID3D11DeviceContext* context;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> recorder;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> params, source;
    ComPtr<ID3D11ShaderResourceView> velocity;
    ComPtr<ID3D11RenderTargetView> output;
    UINT width = 0, height = 0;
    bool conflict = false, explicitCamera = false;

    bool allocate(UINT bytes) {
        if (now.bytes==bytes) return true;
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view.Buffer.NumElements = bytes/16;
        Snapshot next;
        if (FAILED(device->CreateBuffer(&d,nullptr,&next.data)) ||
            FAILED(device->CreateShaderResourceView(next.data.Get(),&view,&next.view))) return false;
        next.bytes = bytes;
        now = std::move(next);
        return true;
    }
    void prepare(UINT w,UINT h) {
        using winrt::check_hresult;
        if (!params) {
            check_hresult(device->CreateVertexShader(g_ReprojectVS,sizeof(g_ReprojectVS),nullptr,&vs));
            check_hresult(device->CreatePixelShader(g_ReprojectPS,sizeof(g_ReprojectPS),nullptr,&ps));
            D3D11_BUFFER_DESC b{};
            b.ByteWidth=sizeof(Params);
            b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            check_hresult(device->CreateBuffer(&b,nullptr,&params));
        }
        if (!recorder) check_hresult(device->CreateDeferredContext(0,&recorder));
        if (w==width && h==height && velocity && output) return;
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w; d.Height=h;
        d.Format=DXGI_FORMAT_R32G32_FLOAT;
        d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.BindFlags=D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> tex;
        check_hresult(device->CreateTexture2D(&d,nullptr,&tex));
        ComPtr<ID3D11RenderTargetView> nextOutput;
        ComPtr<ID3D11ShaderResourceView> nextVelocity;
        check_hresult(device->CreateRenderTargetView(tex.Get(),nullptr,&nextOutput));
        check_hresult(device->CreateShaderResourceView(tex.Get(),nullptr,&nextVelocity));
        output=std::move(nextOutput);
        velocity=std::move(nextVelocity);
        width=w; height=h;
    }

public:
    explicit CameraMotion(ID3D11DeviceContext* ctx) : context(ctx) {
        if (ctx) ctx->GetDevice(&device);
    }
    void advance(bool presented) {
        if (presented && valid()) std::swap(previous,now);
        else previous.ready=false;
        now.ready = conflict = explicitCamera = false;
        now.jitterX = now.jitterY = 0;
        source.Reset();
    }
    bool valid() const { return now.ready && !conflict; }
    bool manual() const { return explicitCamera; }
    bool pair() const { return valid() && previous.ready; }
    // Explicit, row-major storage of a column-vector world-to-clip transform.
    bool set(const float (&vp)[16],float jitterX,float jitterY) {
        explicitCamera=true;
        now.ready=conflict=false;
        if (!std::isfinite(jitterX) || !std::isfinite(jitterY)) return false;
        for (float f : vp) if (!std::isfinite(f)) return false;
        if (!allocate(64)) return false;
        context->UpdateSubresource(now.data.Get(),0,nullptr,vp,0,0);
        now.row=now.transpose=0;
        now.jitterX=jitterX; now.jitterY=jitterY;
        now.ready=true;
        return true;
    }
    void observe(ID3D11Buffer* cb,CameraBinding b,bool rowVectors) {
        if (!cb || !b || explicitCamera || conflict) return;
        if (now.ready) {
            conflict = source.Get()!=cb || now.row!=b.row || now.transpose!=UINT(b.columnMajor!=rowVectors);
            return;
        }
        D3D11_BUFFER_DESC d{};
        cb->GetDesc(&d);
        if (d.ByteWidth<64 || d.ByteWidth>65536 || b.row>(d.ByteWidth-64)/16 || !allocate(d.ByteWidth)) return;
        // Copy before a dynamic buffer is discarded or reused. No CPU Map.
        context->CopyResource(now.data.Get(),cb);
        source=cb;
        now.row=b.row;
        now.transpose=b.columnMajor!=rowVectors;
        now.ready=true;
    }
    std::optional<Frame> reproject(FrameInfo info,ID3D11ShaderResourceView* depth) noexcept {
        if (!depth || !pair()) return {};
        try {
            prepare(info.width,info.height);
            Params p{now.row,previous.row,now.transpose,previous.transpose,float(width),float(height),
                     now.jitterX-previous.jitterX,now.jitterY-previous.jitterY};
            auto cmd=recorder.Get();
            cmd->UpdateSubresource(params.Get(),0,nullptr,&p,0,0);
            cmd->VSSetConstantBuffers(0,1,params.GetAddressOf());
            cmd->PSSetConstantBuffers(0,1,params.GetAddressOf());
            ID3D11ShaderResourceView* views[]{now.view.Get(),previous.view.Get()};
            cmd->VSSetShaderResources(0,2,views);
            cmd->PSSetShaderResources(2,1,&depth);
            cmd->VSSetShader(vs.Get(),nullptr,0);
            cmd->PSSetShader(ps.Get(),nullptr,0);
            cmd->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            D3D11_VIEWPORT vp{0,0,float(width),float(height),0,1};
            cmd->RSSetViewports(1,&vp);
            cmd->OMSetRenderTargets(1,output.GetAddressOf(),nullptr);
            cmd->Draw(3,0);
            ComPtr<ID3D11CommandList> commands;
            winrt::check_hresult(cmd->FinishCommandList(FALSE,&commands));
            context->ExecuteCommandList(commands.Get(),TRUE);
            info.motion={}; // already previous-minus-current pixels
            return Frame{info,depth,velocity.Get()};
        } catch (...) {
            recorder.Reset();
            return {};
        }
    }
};
} // namespace dx11capture::native_detail
