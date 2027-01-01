# D3D11 深度和运动矢量采集层

[DepthMotionLayer.h](DepthMotionLayer.h) 是供自有或获授权的渲染程序调用的单头文件，要求 C++17、Windows SDK、D3D11 功能级别 11.0 及以上。宿主选定主相机深度和速度输出的渲染阶段，在渲染线程上调用两个采集接口。二者可以处于不同阶段。

[原生 DX11 采集层](native/README.md) 从主交换链首次 `Present` 或 `Present1` 取得设备和即时上下文。后续根据绘制、计算及渲染目标切换自动采集。缺少真实 MV 时，用当前深度和相邻两帧的相机矩阵估算静态场景运动。运行 [RunLab.ps1](native/lab/RunLab.ps1) 可验证固定 DX11 样例中的运行时 Hook。原有的编译期接口使用 `.\external\Build.ps1 -TestNative` 测试。两者都无需 ReShade。

允许使用 ReShade 插件的 D3D11 宿主还可以选用[公开回调采集插件](hook/README.md)，复用下文的跨进程发布协议。插件从公开的 `DEPTH` 绑定读取深度。两种接入方式都支持[着色器反射与已知 DXBC 标识匹配](CameraInputs.h)，无需给每张运动纹理设置调试标签。独立移动物体的实际速度仍需要宿主输出 MV。

## 运行离屏自检

在项目根目录执行以下命令。编译需要 Visual Studio C++ x64 工具与 Windows SDK，可在 `Build.ps1` 后追加 `-VsRoot` 指定 VS 目录。

```powershell
# 单独构建并立即运行硬件测试
.\external\Build.ps1 -TestLayer

# 构建后可分别重跑显卡和 WARP 测试
.\work\dx11\DepthMotionTest.exe
.\work\dx11\DepthMotionTest.exe --warp
```

[测试宿主](LayerTest.cpp) 和 [着色器](LayerTest.hlsl) 在离屏目标上写入前景、背景的深度和一个向右 8 像素、向上 4 像素的已知运动场。两个颜色目标具有相同格式，槽位 1 保存运动矢量。采集后清空原缓冲区，再用着色器从副本读取深度和运动，逐像素验证前景的反向位移为 `(-8, +4)`，背景为零，并检查指定的偏移修正。自检还覆盖资源复用、尺寸变化、反向 Z、非零 mip、错帧、缺失资源和不支持的输入。

成功时最后一行是 `PASS: D3D11 depth/motion capture`。若系统提供 D3D11 调试层，自检会检查其警告和错误。只有测试程序执行 CPU 回读。

## 接入渲染循环

每个相机使用独立实例，设备重建时重新创建。下面假设宿主使用零起始的 MRT 槽位 1，保存当前像素的 `currentUV - previousUV`，UV 原点在左上，且不含投影抖动。按宿主的实际约定调整参数。

```cpp
#include "DepthMotionLayer.h"

// 设备初始化阶段，保存 layer 到渲染器成员中
dx11capture::DepthMotionLayer layer(immediateContext);

// 每帧使用主相机颜色帧对应的唯一 frameId 和渲染分辨率
dx11capture::FrameInfo info{frameId, width, height, reversedZ};
info.motion = {-float(width), -float(height), 0, 0};
HRESULT begin = layer.beginFrame(info);

renderMainDepth();
HRESULT depth = layer.captureDepth(frameId);     // DSV 还在绑定时调用

renderVelocity();
HRESULT motion = layer.captureMotion(frameId, 1); // RTV 还在绑定时调用

auto captured = layer.frame(frameId);
if (SUCCEEDED(begin) && SUCCEEDED(depth) && SUCCEEDED(motion) && captured) {
    consumeOnSameContext(captured->depth, captured->motion, captured->info);
} else {
    useColorOnlyPath();
}
```

示例中的渲染和消费函数由宿主提供。若同一绘制阶段同时输出深度和 MV，在最后一次绘制后连续调用两个接口即可。独立阶段则应在对应资源被解绑、清除或覆盖之前调用。采集层通过 [OMGetRenderTargets](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-omgetrendertargets) 读取绑定，用 [CopySubresourceRegion](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-copysubresourceregion) 复制完整子资源，保持宿主原有绑定。

- `frame(id)` 仅在本次 `beginFrame` 之后同一帧号的两份采集都成功时返回。帧号由宿主提供，不能检测宿主误标的内容。必须每帧调用 `beginFrame`，即便该帧没有速度输出。缺失 MV 时保留颜色路径。
- 两个 SRV 的所有权归采集层。请在下一次采集、下一次 `beginFrame` 或销毁实例之前，在同一 immediate context 提交读取命令，读完解除 SRV 绑定。历史帧需自行另存。尺寸和格式不变时复用副本。
- 深度 SRV 按 `Texture2D<float>` 读取设备深度。反向 Z 可用 `1 - z` 统一远近方向。要换算到视空间距离，还需宿主的投影参数。
- MV 按 `Texture2D<float2>` 读取。使用 `rawRG * float2(scaleX, scaleY) + float2(biasX, biasY)` 转换成从当前像素指向上一帧的像素位移，向右、向下为正。已符合约定时使用默认参数。偏移量以像素为单位，可用来扣除已知抖动。宿主必须明确 MV 的语义和槽位，仅靠纹理格式无法识别它。

| 输入 | 支持范围 |
| --- | --- |
| 深度视图 | D16_UNORM、D24_UNORM_S8_UINT、D32_FLOAT、D32_FLOAT_S8X24_UINT |
| 速度视图 | R16G16_FLOAT、R32G32_FLOAT、R16G16_SNORM、R16G16_UNORM |
| 资源 | 单采样、非数组 Texture2D，选定 mip 的宽高与渲染分辨率一致 |
| 返回码 | 未绑定返回 DXGI_ERROR_NOT_FOUND，格式、MSAA 或上下文不支持返回 DXGI_ERROR_UNSUPPORTED，帧号、槽位或尺寸无效返回 E_INVALIDARG |

如果两张纹理已经作为 SRV 提供，也可在 `beginFrame` 之后调用 `layer.captureInputs(frameId, depthSRV, motionSRV)`。深度 SRV 支持 R16_UNORM、R24_UNORM_X8_TYPELESS、R32_FLOAT 和 R32_FLOAT_X8X24_TYPELESS。速度格式同上表。两张视图都取自身的 MostDetailedMip，实际尺寸必须一致。来自不同设备、过期或缺失的输入不会组成有效帧。

计算着色器仅写入 UAV 且没有后续 SRV 读取的速度场、打包进其他通道的运动场和 MSAA 资源，需要宿主先转换到支持的视图。没有速度输出时，采集层不会猜测或自行生成几何运动矢量。

## 发布给另一个进程

在渲染程序中接入 [FramePublisher.h](FramePublisher.h)。一个进程使用一个发布实例，对应外部显示选取的主窗口。在项目根目录执行常规构建 `.\external\Build.ps1`，会把 [PackFrame.hlsl](PackFrame.hlsl) 编译为 `work\external\PackVS.h` 和 `work\external\PackFrame.h`。宿主的包含目录添加 `external\dx11`、`work\external` 和 Windows SDK 的 C++/WinRT 目录。使用 C++17 或更高版本，启用异常处理，定义 `NOMINMAX`，链接 `d3d11.lib`、`dxgi.lib`、`ole32.lib` 和 `windowsapp.lib`。

```cpp
#include "FramePublisher.h"
#include <memory>

// 设备初始化阶段。publisher 和 layer 都要跨帧保留。
std::unique_ptr<dx11capture::FramePublisher> publisher;
try {
    publisher = std::make_unique<dx11capture::FramePublisher>(immediateContext);
} catch (const winrt::hresult_error& e) {
    logGraphicsError(e.code());
}

// 每帧完成上文的深度、MV 和颜色渲染后，在 Present 前调用。
// 即便 layer.frame(frameId) 为空，也照常发布颜色。
if (publisher) {
    HRESULT hr = publisher->publish(frameId, finalColorTexture, layer.frame(frameId));
    if (FAILED(hr)) logGraphicsError(hr);
}
```

`logGraphicsError` 由宿主提供。发布端只使用宿主主动提交的资源。完整的双进程示例在 [IpcTest.h](../IpcTest.h)。设备重建或帧号重新计数时重建发布实例。相机切换或历史重置时，给该帧传入空的可选几何数据。宿主可在切场时重建发布实例以彻底清空颜色历史。

- `frameId` 为单调递增的 64 位渲染帧号。每个真实渲染帧递增 1，跳过发布也要计数。保留相同帧号重试已成功发布的帧会返回 `E_INVALIDARG`。返回 `S_FALSE` 表示槽位或控制区繁忙，该帧跳过即可。
- `finalColorTexture` 需要为本帧的完整客户区 SDR 颜色，单采样、非数组、BGRA8_UNORM 或 RGBA8_UNORM，与采集层的渲染设备相同。颜色、深度和速度必须使用相同的分辨率、视口和像素坐标。动态分辨率需要宿主先对齐坐标、运动幅度和纹理尺寸。缺少深度或 MV 时直接调用 `publish(frameId, finalColorTexture)`。
- 以同一 Windows 会话、相同权限和同一 GPU 运行接收端。对自有程序可用 `.\work\external\ExternalDisplay.exe <进程号> FrameGen Auto`，将占位符替换为十进制 PID。窗口需在前台。选择 `Both` 时沿用原有超分和显示逻辑。强制 `HLSL` 会跳过共享探测。该接口没有给原神客户端安装发布器。

## 同步、可见性与回退

[共享协议](SharedFrames.h) 使用会话内的命名映射、互斥量和就绪事件，按目标窗口 PID 发现发送方。映射仅存放版本、进程号、适配器 LUID、流 GUID、尺寸、帧号、QPC 时间戳、槽号和有效标志。纹理通过 [CreateSharedHandle](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgiresource1-createsharedhandle) 发布，接收端用 [OpenSharedResourceByName](https://learn.microsoft.com/en-us/windows/win32/api/d3d11_1/nf-d3d11_1-id3d11device1-opensharedresourcebyname) 以只读权限打开。对象使用系统默认访问控制，面向同一用户会话下彼此信任的程序。

两张 RGBA16F 纹理轮流发布。每张的上半部保存颜色，下半部保存像素位移、方向统一后的设备深度及精度补偿量。两张共享纹理在 1920×1080 时共占约 63 MiB，此外还有渲染端及接收端本地副本。采集和发布无需 CPU 读取图像。发布端在延迟上下文录制绘制命令，并恢复宿主即时上下文的绑定。

[接收端](../FrameReceiver.h) 先检查元数据，再以零等待时间取得 [IDXGIKeyedMutex](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgikeyedmutex-acquiresync)，复查流、帧号、时间戳和槽位。取不到或已被覆盖就跳过，始终跟进最新的完整帧。两端在提交 GPU 访问后立即释放锁。共享颜色和几何数据来自同一资源，窗口截图不会与共享矢量混用。

[插帧管线](../Renderer.h) 只在同一流的相邻有效帧之间使用几何信息。[中间帧着色器](../Screen.hlsl) 用当前帧到前一帧的 MV 反求采样位置，再核对前后深度、投影边界和颜色。没有相机矩阵时，深度比较采用近似阈值，快速推拉镜头可能误判。像素级判断不可信时保留当前颜色。整帧缺少几何数据或跳号时使用 NVOFA，NVOFA 不可用时使用 HLSL。恢复连续两帧有效数据后重新使用几何插帧。

共享失效、关闭、超过 80 ms 未更新或适配器及尺寸不匹配时，外部显示恢复窗口捕获。新来源首帧只显示原图。控制台按统计周期分别输出三种插帧路径的帧数。

## 双进程自检

```powershell
# 只测共享和插帧。测试会自动创建并退出一个无窗口的子进程
.\work\external\ExternalDisplay.exe --test-ipc
# 同时测试两种真实硬件光流网格和 HLSL 回退
.\external\Test.ps1 -RequireNvofa -SharedFrames
```

自检覆盖实际 D3D11 纹理共享、几何插帧结果、深度遮挡、FSR 放大、错帧、跳号、缺失、重复、流超时、尺寸变化、同进程重新发布、断流和异步读写。测试中主动模拟 NVOFA 错误，以验证 HLSL 能接管同一对颜色帧。
