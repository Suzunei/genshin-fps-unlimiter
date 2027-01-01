#pragma once
#include "FrameReceiver.h"
#include "dx11/FramePublisher.h"
#include "Tests.h"
#include <algorithm>

// The child owns real DSV/RTV outputs and publishes through the public
// integration API. Check exact frames first, then run both sides freely.
struct IpcSteps {
    winrt::handle advance, done;
    explicit IpcSteps(const std::wstring& token) {
        auto prefix = L"Local\\FPSDisplay-Test-" + token;
        advance.attach(CreateEventW(nullptr, FALSE, FALSE, (prefix + L"-step").c_str()));
        done.attach(CreateEventW(nullptr, FALSE, FALSE, (prefix + L"-done").c_str()));
        if (!advance || !done) winrt::throw_last_error();
    }
};

inline int testPublisher(Gpu& gpu, const char* token) {
    using dx11capture::FramePublisher;
    IpcSteps sync(winrt::to_hstring(token).c_str());
    dx11capture::DepthMotionLayer layer(gpu.ctx.get());
    auto host = std::make_unique<FramePublisher>(gpu.ctx.get());
    auto makeDepth = [&](Size s) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = s.w; d.Height = s.h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_D32_FLOAT;
        d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        com_ptr<ID3D11Texture2D> texture;
        com_ptr<ID3D11DepthStencilView> view;
        check_hresult(gpu.device->CreateTexture2D(&d, nullptr, texture.put()));
        check_hresult(gpu.device->CreateDepthStencilView(texture.get(), nullptr, view.put()));
        return view;
    };
    Size s{320, 192};
    auto color = gpu.make(s);
    auto mv = gpu.make(s, DXGI_FORMAT_R16G16_FLOAT);
    auto depth = makeDepth(s);
    // IDs 4 and 9 deliberately have no usable motion. Frame 7 is dropped.
    for (UINT i = 1; i <= 13; ++i) {
        require(WaitForSingleObject(sync.advance.get(), 10000) == WAIT_OBJECT_0, "Reader disappeared");
        if (i == 11) {
            s = {384, 192};
            color = gpu.make(s);
            mv = gpu.make(s, DXGI_FORMAT_R16G16_FLOAT);
            depth = makeDepth(s);
        }
        if (i == 13) {
            host.reset();
            host = std::make_unique<FramePublisher>(gpu.ctx.get());
            // Restart under the same PID. Encode the frame ID independently
            // in color, motion and depth so torn frames can be detected.
            auto target = mv.rtv.get();
            for (UINT k = 1; k <= 192; ++k) {
                float gray = float(k) / 255;
                float rgb[4]{gray,gray,gray,1};
                gpu.ctx->ClearRenderTargetView(color.rtv.get(), rgb);
                gpu.ctx->OMSetRenderTargets(1, &target, depth.get());
                float velocity[4]{(k & 1) ? 1.f : -1.f, (k & 2) ? 2.f : -2.f, 0, 0};
                gpu.ctx->ClearRenderTargetView(target, velocity);
                gpu.ctx->ClearDepthStencilView(depth.get(), D3D11_CLEAR_DEPTH, (k & 4) ? .5f : .25f, 0);
                check_hresult(layer.beginFrame({k, s.w, s.h}));
                check_hresult(layer.captureDepth(k));
                check_hresult(layer.captureMotion(k, 0));
                check_hresult(host->publish(k, color.tex.get(), layer.frame(k)));
                if (k % 4 == 0) Sleep(2);
            }
            SetEvent(sync.done.get());
            require(WaitForSingleObject(sync.advance.get(), 10000) == WAIT_OBJECT_0, "Burst reader disappeared");
            host.reset();
            SetEvent(sync.done.get());
            return 0;
        }
        UINT id = i < 7 ? i : i+1;
        bool second = i % 2 == 0;
        std::vector<UINT> pixels(s.w*s.h);
        for (UINT j = 0; j < pixels.size(); ++j) {
            int v = std::clamp(int(j % s.w) - (second ? 96 : 64), 0, 255);
            pixels[j] = 0xff000000u | (v * 0x10101u);
        }
        gpu.ctx->UpdateSubresource(color.tex.get(), 0, nullptr, pixels.data(), s.w*4, 0);
        auto target = mv.rtv.get();
        gpu.ctx->OMSetRenderTargets(1, &target, depth.get());
        float v[4]{(second ? 32.f : -32.f)/s.w, 0, 0, 0};
        gpu.ctx->ClearRenderTargetView(target, v);
        gpu.ctx->ClearDepthStencilView(depth.get(), D3D11_CLEAR_DEPTH, i == 3 ? .15f : .75f, 0);
        check_hresult(layer.beginFrame({id, s.w, s.h, true, {-float(s.w), -float(s.h)}}));
        check_hresult(layer.captureDepth(id));
        if (i != 4) check_hresult(layer.captureMotion(id, 0));
        auto data = layer.frame(id);
        if (i == 8) data->info.id--; // ensure a mislabeled payload is discarded
        auto hr = host->publish(id, color.tex.get(), data);
        check_hresult(hr);
        require(hr == S_OK, "Test publisher unexpectedly busy");
        require(host->publish(id, color.tex.get(), data) == E_INVALIDARG, "Duplicate ID published");
        com_ptr<ID3D11RenderTargetView> bound;
        com_ptr<ID3D11DepthStencilView> boundDepth;
        gpu.ctx->OMGetRenderTargets(1, bound.put(), boundDepth.put());
        require(bound.get() == target && boundDepth == depth, "Publisher clobbered renderer bindings");
        gpu.ctx->OMSetRenderTargets(0, nullptr, nullptr);
        SetEvent(sync.done.get());
    }
    return 1;
}

inline void testIpc(Gpu& gpu) {
    using Path = MotionPath;
    GUID test{};
    check_hresult(CoCreateGuid(&test));
    wchar_t token[40]{}, exe[MAX_PATH]{};
    check_bool(StringFromGUID2(test, token, 40) != 0);
    check_bool(GetModuleFileNameW(nullptr, exe, MAX_PATH) != 0);
    IpcSteps sync(token);
    std::wstring command = L"\"" + std::wstring(exe) + L"\" --test-publisher " + token;
    STARTUPINFOW start{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION child{};
    check_bool(CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                              nullptr, nullptr, &start, &child));
    winrt::handle process{child.hProcess}, thread{child.hThread};
    FrameReceiver receiver(child.dwProcessId);
    auto pipe = std::make_unique<Pipeline>(gpu, Size{320,192}, Size{640,384}, true, true);
    auto step = [&] {
        check_bool(SetEvent(sync.advance.get()));
        HANDLE handles[]{sync.done.get(), process.get()};
        require(WaitForMultipleObjects(2, handles, FALSE, 10000) == WAIT_OBJECT_0, "Publisher failed or timed out");
    };
    auto receive = [&] {
        for (int retry = 0; retry < 50; ++retry) {
            auto frame = receiver.receive(*pipe);
            if (frame) return *frame;
            Sleep(1);
        }
        throw std::runtime_error("Expected fresh GPU surface from child process");
    };
    for (UINT i = 1; i <= 12; ++i) {
        step();
        if (i == 11) {
            require(!receiver.receive(*pipe) && !receiver.fresh(), "Unmatched resolution accepted");
            pipe = std::make_unique<Pipeline>(gpu, Size{384,192}, Size{640,384}, true, true, MotionBackend::Hlsl);
        }
        auto n = receive();
        require(n.id == (i < 7 ? i : i+1) && n.geometry == UINT(i != 4 && i != 8), "Incorrect frame metadata");
        require(!receiver.receive(*pipe), "Duplicate frame consumed");
        auto center = [&](const Texture& t) {
            return readback(gpu, t.tex.get())[96 * pipe->input.w + 160] & 255;
        };
        require(center(pipe->current) == (i%2 ? 96u : 64u), "Color and frame ID diverged");
        if (i == 1 || i == 11) {
            require(!pipe->geometryPair, "First frame used stale geometry");
            continue;
        }
        bool wantGeometry = i == 2 || i == 3 || i == 6 || i == 10 || i == 12;
        if (i == 8 && pipe->nv) {
            pipe->nv->api.nvOFExecute = [](NvOFHandle, const NV_OF_EXECUTE_INPUT_PARAMS*, NV_OF_EXECUTE_OUTPUT_PARAMS*) {
                return NV_OF_ERR_GENERIC;
            };
        }
        if (i == 8) puts("TEST: simulating NVOFA failure with shared color only.");
        auto fallback = (pipe->nv && i != 8) ? Path::Nvofa : Path::Hlsl;
        auto path = pipe->interpolate();
        require(path == (wantGeometry ? Path::Geometry : fallback), "Incorrect motion backend");
        if (wantGeometry) {
            auto value = center(pipe->middle);
            require(value == (i == 3 ? 96u : 80u), "Midpoint or depth rejection failed");
            if (i == 2) {
                pipe->synthesize(path, .25f);
                require(center(pipe->middle) == 88u, "Geometry quarter-time failed");
                pipe->synthesize(path, .75f);
                require(center(pipe->middle) == 72u, "Geometry three-quarter-time failed");
                puts("PASS: 4x depth and motion samples 88 / 80 / 72.");
                pipe->synthesize(path, .5f);
            }
            auto scaled = gpu.make(pipe->output);
            pipe->render(scaled.rtv.get(), true);
            require((readback(gpu, scaled.tex.get())[192*640+320] & 255) != 0, "FSR output missing");
        }
        printf("IPC frame %llu: %s\n", static_cast<unsigned long long>(n.id),
               path == Path::Geometry ? "depth + MV" : path == Path::Nvofa ? "NVOFA" : "HLSL");
        if (i == 10) {
            Sleep(95);
            require(!receiver.receive(*pipe) && !receiver.fresh(), "Stale surface accepted");
        }
    }
    // Check GPU samples against the ID while the writer laps a slow reader.
    auto priorStream = pipe->latest.stream;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.Format = dx11capture::ipc::format;
    com_ptr<ID3D11Texture2D> sample;
    check_hresult(gpu.device->CreateTexture2D(&desc, nullptr, sample.put()));
    D3D11_BOX pixel{0,0,0,1,1,1};
    UINT count = 0;
    std::uint64_t previous = 0;
    auto deadline = GetTickCount64() + 8000;
    check_bool(SetEvent(sync.advance.get()));
    while (WaitForSingleObject(sync.done.get(), 0) == WAIT_TIMEOUT) {
        require(GetTickCount64() < deadline, "Async test timed out");
        auto n = receiver.receive(*pipe);
        if (!n || n->stream == priorStream) { Sleep(1); continue; }
        auto id = n->id;
        require(id > previous && n->geometry, "Reordered frame or missing geometry");
        require(!pipe->geometryPair || (previous && id == previous + 1), "Gap reused motion vectors");
        previous = id;
        auto gray = readback(gpu, pipe->current.tex.get())[0] & 255;
        require(gray == id, "Shared color tore during slot reuse");
        gpu.ctx->CopySubresourceRegion(sample.get(), 0, 0,0,0, pipe->geometry.tex.get(), 0, &pixel);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check_hresult(gpu.ctx->Map(sample.get(), 0, D3D11_MAP_READ, 0, &mapped));
        // Exact IEEE FP16 encodings of +1/-1, +2/-2 and 0.5/0.25.
        auto h = static_cast<const std::uint16_t*>(mapped.pData);
        bool ok = h[0] == ((id&1) ? 0x3c00 : 0xbc00) && h[1] == ((id&2) ? 0x4000 : 0xc000) &&
                  h[2] == ((id&4) ? 0x3800 : 0x3400);
        gpu.ctx->Unmap(sample.get(), 0);
        require(ok, "Shared depth or motion tore during slot reuse");
        ++count;
        Sleep(2);
    }
    require(count >= 3, "Too few asynchronous samples");
    printf("PASS: stream restart, %u asynchronous snapshots from 192 attempts, no tearing.\n", count);
    step();
    require(!receiver.receive(*pipe) && !receiver.fresh(), "Closed stream retained");
    require(WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0, "Test publisher did not exit");
    DWORD status = 1;
    check_bool(GetExitCodeProcess(process.get(), &status));
    require(status == 0, "Test publisher exited with error");
    auto capture = gpu.make(pipe->input);
    D3D11_BOX crop{0,0,0,pipe->input.w,pipe->input.h,1};
    pipe->push(capture.tex.get(), crop);
    pipe->push(capture.tex.get(), crop);
    require(pipe->interpolate() == Path::Hlsl, "Capture fallback reused obsolete geometry");
    puts("PASS: two processes, frame sync, depth rejection, color fallback, resize, stale and closed streams.");
}
