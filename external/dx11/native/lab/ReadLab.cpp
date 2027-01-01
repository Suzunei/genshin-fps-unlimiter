// Independent GPU reader. Only the FramePublisher protocol crosses into
// this process. The observer's own status counters are not used here.
#include "../../SharedFrames.h"
#include <DirectXPackedVector.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

using namespace dx11capture::ipc;
using DirectX::PackedVector::XMConvertHalfToFloat;

static void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Reader {
    com_ptr<ID3D11Device> dev;
    com_ptr<ID3D11DeviceContext> ctx;
    com_ptr<ID3D11Texture2D> copy, source[2];
    com_ptr<IDXGIKeyedMutex> gate[2];
    LUID adapter{};
    GUID stream{};
    unsigned epoch=0, verified[2][4]{};
    std::uint64_t last=0;

    Reader() {
        check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
                                       D3D11_SDK_VERSION,dev.put(),nullptr,ctx.put()));
        adapter=adapterId(dev.get());
        D3D11_TEXTURE2D_DESC d{};
        d.Width=d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.Height=2;
        d.Usage=D3D11_USAGE_STAGING;
        d.Format=format;
        d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        check_hresult(dev->CreateTexture2D(&d,nullptr,copy.put()));
    }

    void inspect(const Notice& n) {
        D3D11_MAPPED_SUBRESOURCE m{};
        check_hresult(ctx->Map(copy.get(),0,D3D11_MAP_READ,0,&m));
        auto rgb=static_cast<const uint16_t*>(m.pData);
        auto data=reinterpret_cast<const uint16_t*>(static_cast<const BYTE*>(m.pData)+m.RowPitch);
        float v=XMConvertHalfToFloat(rgb[0]);
        float x=XMConvertHalfToFloat(data[0]), y=XMConvertHalfToFloat(data[1]);
        float z=XMConvertHalfToFloat(data[2])+XMConvertHalfToFloat(data[3])/4096.f;
        ctx->Unmap(copy.get(),0);

        // Color independently identifies the phase, even if the reader missed frames.
        require(std::isfinite(v) && v>=.19f && v<=.81f,"Unexpected color");
        int phase=int(std::lround(v*5))-1;
        require(phase>=0 && phase<4 && std::abs(v-.2f*(phase+1))<.002f,"Unexpected scene");
        if (phase==3 && !n.geometry) return; // first frame of camera history
        static const char* label[]{"PS","CS","missing MV","camera"};
        constexpr float expected[][3]{{-8,4,.25f},{6,-3,.75f},{0,0,0},{-2,1,.5f}};
        auto ref=expected[phase];
        bool valid=n.geometry==UINT(phase!=2) && std::abs(x-ref[0])<=.008f &&
                   std::abs(y-ref[1])<=.004f && std::abs(z-ref[2])<.00001f;
        auto& count=verified[epoch-1][phase];
        if (!count || !valid) printf("Stream %u %s: frame=%llu geometry=%u depth=%.5f MV=(%.5f, %.5f) px\n",
            epoch,label[phase],n.id,n.geometry,z,x,y);
        require(valid,"Actual atlas pixels disagree with the rendered scene");
        ++count;
    }
    void read(Channel& channel,DWORD pid) {
        Notice n{};
        if (!channel.read(n) || !n.protocol || n.id<=last) return;
        require(n.protocol==version && n.pid==pid && n.width==320 && n.height==192 && n.slot<2 &&
                n.stream!=GUID_NULL && n.adapter.LowPart==adapter.LowPart && n.adapter.HighPart==adapter.HighPart,
                "Invalid notice or wrong adapter");
        if (n.stream!=stream) {
            for (int k=0;k<2;++k) { gate[k]=nullptr; source[k]=nullptr; }
            stream=n.stream;
            require(++epoch<=2,"Unexpected stream restart");
        }
        auto i=n.slot;
        if (!source[i]) {
            auto hr=dev.as<ID3D11Device1>()->OpenSharedResourceByName(
                textureName(n).c_str(),DXGI_SHARED_RESOURCE_READ,IID_PPV_ARGS(source[i].put()));
            if (FAILED(hr)) return; // the stream may have closed during a resize
            D3D11_TEXTURE2D_DESC d{};
            source[i]->GetDesc(&d);
            require(d.Width==n.width && d.Height==n.height*2 && d.Format==format,"Invalid atlas");
            gate[i]=source[i].as<IDXGIKeyedMutex>();
        }
        Access access(gate[i].get());
        if (!access) return;
        Notice check{};
        if (!channel.read(check) || n.id!=check.id || n.stream!=check.stream || n.slot!=check.slot) return;
        for (UINT j=0;j<2;++j) {
            UINT x=n.width/2, y=n.height/2+n.height*j;
            D3D11_BOX pixel{x,y,0,x+1,y+1,1};
            ctx->CopySubresourceRegion(copy.get(),0,0,j,0,source[i].get(),0,&pixel);
        }
        access.release();
        inspect(n);
        last=n.id;
    }
    bool complete() const {
        for (const auto& samples:verified)
            for (auto count:samples) if (count<2) return false;
        return true;
    }
};

int main(int argc,char** argv) try {
    winrt::init_apartment();
    require(argc==2,"Expected lab channel number");
    DWORD pid=std::strtoul(argv[1],nullptr,10);
    require(pid!=0,"Invalid channel number");
    Reader reader;
    Channel link;
    auto limit=GetTickCount64()+9000;
    bool opened=false;
    while (!reader.complete() && GetTickCount64()<limit) {
        if (!opened) opened=link.open(pid,false);
        if (opened) {
            WaitForSingleObject(link.ready.get(),10);
            reader.read(link,pid);
        } else Sleep(2);
    }
    require(reader.complete(),"Insufficient independent pixel samples before/after ResizeBuffers");
    puts("PASS: both IPC streams, PS/CS, missing MV and camera motion verified by a second process.");
    return 0;
} catch (const winrt::hresult_error& e) {
    fprintf(stderr,"ReadLab HRESULT 0x%08x\n",unsigned(e.code().value)); return 1;
} catch (const std::exception& e) {
    fprintf(stderr,"ReadLab: %s\n",e.what()); return 1;
}
