// Exercise the actual SDK C interface in a separate renderer translation unit.
#define CINTERFACE
#define COBJMACROS
#define D3D11_NO_HELPERS
#include "NativeHooks.h"

extern "C" HRESULT NativeSdkPresent(IDXGISwapChain1* chain, UINT flags) {
    return IDXGISwapChain1_Present(chain,0,flags);
}

extern "C" void NativeSdkDraw(ID3D11DeviceContext* ctx, ID3D11PixelShader* shader,
                              ID3D11ShaderResourceView* depth) {
    ID3D11DeviceContext_PSSetShader(ctx,shader,nullptr,0);
    ID3D11DeviceContext_PSSetShaderResources(ctx,5,1,&depth);
    ID3D11DeviceContext_Draw(ctx,3,0);
    depth=nullptr;
    ID3D11DeviceContext_PSSetShaderResources(ctx,5,1,&depth);
}
