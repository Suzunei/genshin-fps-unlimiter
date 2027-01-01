#pragma once
#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <charconv>
#include <cstring>

namespace dx11capture::inputs {
using Microsoft::WRL::ComPtr;

// A texture can be anonymous even when the consuming shader still has its
// resource binding table. Store the result on the shader, not in a pointer
// cache: D3D11 can intern shaders and recycle their addresses.
inline constexpr GUID slotsKey{0xab9c5d88,0x4bea,0x4098,{0x87,0xf8,0x96,0x27,0xfa,0x21,0x01,0x31}};
inline constexpr UINT missing = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
struct Slots {
    UINT depth = missing, motion = missing;
    bool pair() const { return depth < missing && motion < missing && depth != motion; }
};

// Optional exact binding for a known DXBC program with stripped reflection.
// Use the 16 bytes following the "DXBC" magic, in file order. A slot without
// a shader ID would match unrelated passes, so it is never accepted.
class Profile {
    unsigned char id[16]{};
    Slots slots{};
public:
    bool set(const char* hex, UINT motion, UINT depth = missing) noexcept {
        slots = {};
        if (!hex || std::strlen(hex) != 32 || motion >= missing || depth > missing || depth == motion)
            return false;
        bool nonzero = false;
        for (auto& byte : id) {
            auto result = std::from_chars(hex,hex+2,byte,16);
            if (result.ec != std::errc{} || result.ptr != hex+2) return false;
            nonzero |= byte != 0;
            hex += 2;
        }
        if (!nonzero) return false;
        slots = {depth,motion};
        return true;
    }
    Slots match(const char* code, SIZE_T size) const noexcept {
        if (slots.motion < missing && size >= 32 && !std::memcmp(code,"DXBC",4) &&
            !std::memcmp(code+4,id,sizeof(id))) return slots;
        return {};
    }
};

inline void inspect(ID3D11DeviceChild* shader, const void* code, SIZE_T size, const Profile& profile) noexcept {
    if (!shader || !code || !size) return;
    auto first = static_cast<const char*>(code);
    auto slots = profile.match(first,size);
    if (slots.motion < missing) {
        shader->SetPrivateData(slotsKey, sizeof(slots), &slots);
        return;
    }
    // Skip reflection for the large majority of shaders at load time.
    constexpr char key[] = "CameraMotionVectorsTexture";
    constexpr char depthKey[] = "CameraDepthTexture";
    if (std::search(first, first + size, key, key + sizeof(key)) == first + size &&
        std::search(first, first + size, depthKey, depthKey + sizeof(depthKey)) == first + size) return;
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(code, size, IID_PPV_ARGS(&reflection)))) return;
    D3D11_SHADER_DESC desc{};
    if (FAILED(reflection->GetDesc(&desc))) return;
    for (UINT i = 0; i < desc.BoundResources; ++i) {
        D3D11_SHADER_INPUT_BIND_DESC b{};
        if (FAILED(reflection->GetResourceBindingDesc(i, &b)) || !b.Name) return;
        const char* name = *b.Name == '_' ? b.Name + 1 : b.Name;
        UINT* slot = nullptr;
        if (!std::strcmp(name, key)) slot = &slots.motion;
        else if (!std::strcmp(name, depthKey)) slot = &slots.depth;
        else continue;
        if (*slot != missing || b.Type != D3D_SIT_TEXTURE || b.Dimension != D3D_SRV_DIMENSION_TEXTURE2D ||
            b.BindCount != 1 || b.BindPoint >= missing) return;
        *slot = b.BindPoint;
    }
    if (slots.motion < missing || slots.depth < missing) shader->SetPrivateData(slotsKey, sizeof(slots), &slots);
}

inline Slots lookup(ID3D11DeviceChild* shader) noexcept {
    Slots slots;
    UINT size = sizeof(slots);
    if (shader && shader->GetPrivateData(slotsKey, &size, &slots) == S_OK && size == sizeof(slots))
        return slots;
    return {};
}

inline Slots current(ID3D11DeviceContext* ctx, bool compute) noexcept {
    if (compute) {
        ComPtr<ID3D11ComputeShader> shader;
        ctx->CSGetShader(&shader, nullptr, nullptr);
        return lookup(shader.Get());
    }
    ComPtr<ID3D11PixelShader> shader;
    ctx->PSGetShader(&shader, nullptr, nullptr);
    return lookup(shader.Get());
}

inline ComPtr<ID3D11ShaderResourceView> resource(ID3D11DeviceContext* ctx, bool compute, UINT slot) noexcept {
    ComPtr<ID3D11ShaderResourceView> view;
    if (slot < missing) {
        if (compute) ctx->CSGetShaderResources(slot, 1, &view);
        else ctx->PSGetShaderResources(slot, 1, &view);
    }
    return view;
}
} // namespace dx11capture::inputs
