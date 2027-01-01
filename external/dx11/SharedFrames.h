#pragma once
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <winrt/base.h>
#include <cstdint>
#include <string>
#include <utility>
#include <objbase.h>

namespace dx11capture::ipc {
using winrt::com_ptr;
using winrt::check_hresult;
using winrt::check_bool;

// A single writer announces only its last completed slot. No pointers,
// process handles or game structures cross the process boundary.
constexpr UINT version = 1;
constexpr auto format = DXGI_FORMAT_R16G16B16A16_FLOAT;
struct Notice {
    UINT protocol, pid, width, height;
    LUID adapter;
    GUID stream;
    std::uint64_t id;
    std::int64_t stamp;
    UINT slot, geometry;
};
static_assert(sizeof(Notice) == 64);

inline std::int64_t now100ns() {
    static const auto hz = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (t.QuadPart / hz) * 10000000 + (t.QuadPart % hz) * 10000000 / hz;
}

inline LUID adapterId(ID3D11Device* device) {
    com_ptr<IDXGIDevice> dx;
    check_hresult(device->QueryInterface(IID_PPV_ARGS(dx.put())));
    com_ptr<IDXGIAdapter> adapter;
    check_hresult(dx->GetAdapter(adapter.put()));
    DXGI_ADAPTER_DESC d{};
    check_hresult(adapter->GetDesc(&d));
    return d.AdapterLuid;
}

inline std::wstring name(DWORD pid) {
    return L"Local\\FPSDisplay-Frames-v1-" + std::to_wstring(pid);
}

inline std::wstring textureName(const Notice& n) {
    wchar_t guid[40]{};
    check_bool(StringFromGUID2(n.stream, guid, 40) != 0);
    return name(n.pid) + L"-" + guid + L"-" + std::to_wstring(n.slot);
}

class Channel {
    winrt::handle mapping, gate;
    Notice* memory = nullptr;
    struct Guard {
        HANDLE mutex;
        DWORD result;
        explicit Guard(HANDLE h) : mutex(h), result(WaitForSingleObject(h, 0)) {}
        ~Guard() {
            if (result == WAIT_OBJECT_0 || result == WAIT_ABANDONED) ReleaseMutex(mutex);
        }
    };
public:
    winrt::handle ready;
    Channel() = default;
    Channel(const Channel&) = delete;
    ~Channel() { if (memory) UnmapViewOfFile(memory); }

    bool open(DWORD pid, bool writer) {
        const auto base = name(pid);
        const auto lock = base + L"-gate", signal = base + L"-ready";
        mapping.attach(writer ?
            CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Notice), base.c_str()) :
            OpenFileMappingW(FILE_MAP_READ, FALSE, base.c_str()));
        if (!mapping) {
            if (!writer) return false;
            winrt::throw_last_error();
        }
        gate.attach(writer ? CreateMutexW(nullptr, FALSE, lock.c_str()) :
            OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, lock.c_str()));
        if (!gate) winrt::throw_last_error();
        ready.attach(writer ? CreateEventW(nullptr, FALSE, FALSE, signal.c_str()) :
            OpenEventW(SYNCHRONIZE, FALSE, signal.c_str()));
        if (!ready) winrt::throw_last_error();
        memory = static_cast<Notice*>(MapViewOfFile(mapping.get(), writer ? FILE_MAP_WRITE : FILE_MAP_READ,
                                                    0, 0, sizeof(Notice)));
        if (!memory) winrt::throw_last_error();
        return true;
    }
    bool read(Notice& n) const {
        Guard lock(gate.get());
        if (lock.result != WAIT_OBJECT_0) return false;
        n = *memory;
        return true;
    }
    bool write(const Notice& n) {
        {
            Guard lock(gate.get());
            if (lock.result != WAIT_OBJECT_0 && lock.result != WAIT_ABANDONED) return false;
            *memory = n;
        }
        SetEvent(ready.get());
        return true;
    }
};

// Both sides use key 0. A slow or absent reader never holds up a writer.
// The reader rechecks the notice after acquisition to reject slot reuse.
class Access {
    IDXGIKeyedMutex* mutex;
public:
    explicit Access(IDXGIKeyedMutex* m) : mutex(m) {
        HRESULT hr = m->AcquireSync(0, 0);
        if (hr == S_OK) return;
        mutex = nullptr;
        if (hr != WAIT_TIMEOUT) winrt::throw_hresult(FAILED(hr) ? hr : E_FAIL);
    }
    Access(const Access&) = delete;
    explicit operator bool() const { return mutex != nullptr; }
    void release() {
        if (mutex) check_hresult(std::exchange(mutex, nullptr)->ReleaseSync(0));
    }
    ~Access() { if (mutex) mutex->ReleaseSync(0); }
};
} // namespace dx11capture::ipc
