#pragma once
#include "Renderer.h"
#include <optional>

// One receiver follows the process owning the selected window. The shared
// path never pairs a WGC texture with a guessed renderer frame number.
class FrameReceiver {
    using Notice = dx11capture::ipc::Notice;
    struct Slot {
        Texture atlas;
        com_ptr<IDXGIKeyedMutex> mutex;
        GUID stream{};
    };
    DWORD pid;
    std::unique_ptr<dx11capture::ipc::Channel> channel;
    Slot slots[2];
    LUID adapter{};
    Notice last{};
    ULONGLONG nextProbe = 0;

    void openSlot(Gpu& gpu, Slot& slot, const Notice& n) {
        using namespace dx11capture::ipc;
        Slot next;
        auto& atlas = next.atlas;
        check_hresult(gpu.device.as<ID3D11Device1>()->OpenSharedResourceByName(
            textureName(n).c_str(), DXGI_SHARED_RESOURCE_READ, IID_PPV_ARGS(atlas.tex.put())));
        D3D11_TEXTURE2D_DESC d{};
        atlas.tex->GetDesc(&d);
        if (d.Format != format || d.Width != n.width || d.Height != n.height*2 ||
            d.ArraySize != 1 || d.MipLevels != 1 || d.SampleDesc.Count != 1 ||
            !(d.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX))
            winrt::throw_hresult(E_INVALIDARG);
        check_hresult(gpu.device->CreateShaderResourceView(atlas.tex.get(), nullptr, atlas.srv.put()));
        next.mutex = atlas.tex.as<IDXGIKeyedMutex>();
        next.stream = n.stream;
        slot = std::move(next);
    }

public:
    explicit FrameReceiver(DWORD process) : pid(process) {}

    void reset() {
        channel.reset();
        slots[0] = slots[1] = {};
        last = {};
        nextProbe = 0;
    }

    HANDLE event() const { return channel ? channel->ready.get() : nullptr; }
    bool fresh() const {
        return last.stamp && dx11capture::ipc::now100ns() - last.stamp <= 800000;
    }

    std::optional<Notice> receive(Pipeline& pipe) {
        using namespace dx11capture::ipc;
        try {
            if (!channel) {
                if (GetTickCount64() < nextProbe) return {};
                nextProbe = GetTickCount64() + 500;
                auto link = std::make_unique<Channel>();
                if (!link->open(pid, false)) return {};
                adapter = adapterId(pipe.gpu.device.get());
                channel = std::move(link);
            }
            Notice n{};
            if (!channel->read(n)) return {};
            auto now = now100ns();
            if (n.protocol != version || n.pid != pid || n.slot >= 2 || n.geometry > 1 ||
                n.width != pipe.input.w || n.height != pipe.input.h || !pipe.generate ||
                n.adapter.LowPart != adapter.LowPart || n.adapter.HighPart != adapter.HighPart ||
                n.stamp <= 0 || n.stamp > now || now - n.stamp > 800000 || n.stream == GUID_NULL) {
                if (last.stamp) {
                    slots[0] = slots[1] = {};
                    last = {};
                }
                return {};
            }
            if (last.stream == n.stream && (n.id <= last.id || n.stamp <= last.stamp)) return {};
            auto& slot = slots[n.slot];
            if (!slot.mutex || slot.stream != n.stream)
                openSlot(pipe.gpu, slot, n);
            Access access(slot.mutex.get());
            if (!access) return {};
            Notice check{};
            if (!channel->read(check) || check.stream != n.stream || check.slot != n.slot ||
                check.id != n.id || check.stamp != n.stamp || now100ns() - n.stamp > 800000)
                return {};
            pipe.pushShared(n, slot.atlas);
            access.release();
            last = n;
            return n;
        } catch (const winrt::hresult_error& e) {
            std::printf("D3D11 frame sharing unavailable (0x%08x), using window capture.\n",
                        unsigned(e.code().value));
            reset();
            pipe.resetShared();
            nextProbe = GetTickCount64() + 1000;
            return {};
        }
    }
};
