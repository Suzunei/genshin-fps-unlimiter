#pragma once
#include <d3d11.h>
#include <objbase.h>

namespace dx11capture {
// ReShade can return its proxy from backBuffer->GetDevice() while its
// native immediate context returns the underlying device. A shared private
// data store identifies the same device even when COM identities differ.
// A matching adapter alone would also accept unrelated D3D11 devices.
inline bool sameDevice(ID3D11Device* device, ID3D11Device* owner) noexcept {
    if (!device || !owner) return false;
    if (device == owner) return true;
    GUID key{};
    if (FAILED(CoCreateGuid(&key)) || FAILED(device->SetPrivateData(key,sizeof(key),&key))) return false;
    GUID value{};
    UINT size = sizeof(value);
    HRESULT hr = owner->GetPrivateData(key,&size,&value);
    device->SetPrivateData(key,0,nullptr);
    return hr == S_OK && size == sizeof(value) && key == value;
}
} // namespace dx11capture
