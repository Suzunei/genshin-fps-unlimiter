# 原生 DX11 深度与运动矢量采集

[NativeLayer.h](NativeLayer.h) 在首次非测试的 `Present` 或 `Present1` 中从原始交换链取得 `ID3D11Device` 和即时上下文。后续帧在绘制、调度和切换目标时保存深度与 MV。没有真实 MV 时可用两帧相机矩阵与当前深度重投影。运行时实验和编译期接口共用采集与发布逻辑，都无需 ReShade。

## 原版程序的离线验证

[NVIDIA NGX DX11 样例实测](replay/README.md) 使用未适配、未重编的官方 EXE。NativeLayer 直接接收回放中 `Present` 的交换链，无需 `Dx11LabMainSurface`。本机运行 `.\external\dx11\native\replay\RunReplay.ps1` 可复测，打开 `work\replay\Inspect.html` 可逐像素查看深度与速度。这条路径只读本地图形记录，不在原程序内实时运行。下方的旧实验 DLL 仍使用其专用宿主入口。

## 用固定的 DX11 样例验证运行时 Hook

在项目根目录运行。测试要求活动的 Windows 桌面合成器。已有本机产物时，第一条命令即可完成验证。

```powershell
# 直接复测，无编译步骤
.\external\dx11\native\lab\RunLab.ps1

# 仅在全新的工作目录中创建独立样例和 SHA256 记录。已有样例时拒绝覆盖
.\external\Build.ps1 -LabHost -VsRoot 'H:\C++'

# 只更新 DLL
.\external\Build.ps1 -LiveNative -VsRoot 'H:\C++'

# 更新 DLL 和独立读回程序，验证已有样例
.\external\Build.ps1 -TestLiveNative -VsRoot 'H:\C++'
```

1. [Dx11Lab.exe](lab/Dx11Lab.cpp) 自行创建 320×192 合成交换链并先独立渲染。它使用原始 COM 方法，不包含 NativeLayer 头文件、不链接采集库。运行时测试会校验 EXE 的 SHA256 和修改时间。
2. 样例通过自己的观察器入口加载 [Dx11LabObserver.dll](lab/LabObserver.cpp)，只公开当前主交换链。[运行时观察器](lab/LabDispatch.cpp) 在这个交换链实例上临时替换 COM 分派表。首次正常呈现后，它才开始跟踪 NativeLayer 取得的设备和上下文。样例核对试探性呈现不会提前启动跟踪，脚本比较双方记录的三个 COM 指针。
3. 样例直接调用 `Draw` 和 `Dispatch`，深度与 MV 均没有对象标签，且存在同格式的干扰纹理。样例在呈现前解绑并清空两个目标。[ReadLab.exe](lab/ReadLab.cpp) 在独立进程和设备上读共享图集，通过颜色辨认场景，检查中心像素的几何标志、深度和位移。调用 `ResizeBuffers` 后用同一尺寸重建交换链缓冲区，再验证一遍新共享流。
4. 样例请求卸载观察器，核对三个实例的原始分派表均已恢复，释放 DLL 后继续渲染。外部读回只用于测试，正常采集不需要把纹理读回 CPU。

| 测试阶段 | 预期设备深度 | 预期运动，像素 |
|---|---:|---|
| PS 同时采样深度和 MV | 0.25 | (-8, +4) |
| CS 同时采样深度和 MV | 0.75 | (+6, -3) |
| 缺失 MV 和相机 | 只发布颜色 | 几何标志为 0 |
| 仅有深度和两帧相机 | 0.50 | (-2, +1) |

真实 MV 使用样例约定的当前帧减上一帧 UV，观察器将其转换成上一帧减当前帧的像素位移。源纹理和图集采用 FP16，读回允许少量量化误差。

**适用范围**　运行时后端只在这个支持加载观察器的单渲染线程样例上验证。首次安装需要样例自己的加载入口，后续更新 DLL 无需重编样例。没有通用进程附加、系统 DLL 修改或游戏客户端接入。仅运行外部显示程序仍从窗口捕获颜色。

实验依赖 x64 Windows SDK 的 COM 布局，并要求样例的 `IDXGISwapChain4`、`ID3D11Device5` 和 `ID3D11DeviceContext4` 扩展接口与原始接口地址相同。回调执行期间恢复驱动原始分派，其他线程并发调用或其他驱动版本未验证。着色器反射只覆盖观察器开始跟踪后收到的创建调用。样例在首次呈现后重新创建着色器，无法据此判断已缓存着色器或其他程序的识别率。

## 编译期接口的构建和验证

从项目根目录运行。需要 Visual Studio x64 C++ 工具、Windows SDK、FXC 和 C++/WinRT。可将 `-VsRoot` 改为本机安装路径，或省略让脚本查找。

```powershell
# 只构建采集静态库与所需头文件
.\external\Build.ps1 -Native -VsRoot 'H:\C++'

# 重新构建静态库，链接并运行离屏测试
.\external\Build.ps1 -TestNative -VsRoot 'H:\C++'

# 直接运行已构建的测试
.\work\native\NativeLayerTest.exe
```

[测试宿主](NativeTest.cpp) 和[独立 SDK 调用文件](NativeSdkTest.cpp) 使用真实 DXGI 合成交换链。测试从另一个 D3D11 设备回读共享纹理，核对两种深度下的位移 `(-8,+4)`、`(-4,+2)` 以及真实 MV 优先时的 `(+2,-1)`。另测反向 Z、越界、不可逆矩阵、资源复用、切镜头、抖动、断帧和尺寸变化。兼容接口的双进程测试还会模拟一次 NVOFA 失败，检查 HLSL 回退与异步共享。测试需要活动的 Windows 桌面合成器，`DXGI_STATUS_OCCLUDED` 帧不会发布。

## 编译期宿主接入

下面的静态库模式需要重新编译宿主。它只覆盖经过 SDK 宏的调用，直接调用 `ctx->Draw(...)` 或 `swap->Present(...)` 会绕过编译期回调。

将 `external\dx11\native`、`work\native`、Windows SDK 的 C++/WinRT 目录加入包含路径。示例采用 x64、C++20、`/MT /EHsc /DNOMINMAX`。链接 `work\native\NativeHooks.lib`、`d3d11.lib`、`d3dcompiler.lib`、`dxgi.lib`、`dxguid.lib`、`ole32.lib` 和 `windowsapp.lib`。如宿主采用其他运行库配置，可使用相同配置直接编译 [NativeHooks.cpp](NativeHooks.cpp)，此时移除静态库链接。构建生成的接口、命令和着色器头文件都在 `work\native` 中。

在渲染线程上创建一个长期存活的 `NativeLayer`。注册作用域应覆盖着色器创建和主交换链的整个渲染循环。每个提交相关命令的源文件都要包含 `NativeHooks.h`。下面省略宿主的资源创建、视口、目标绑定及循环控制。

```cpp
#include "NativeLayer.h"
#include "NativeHooks.h"

dx11capture::NativeOptions settings{};
settings.reversedZ = true;                 // 按宿主投影设置
settings.uv = true;
settings.motion = {-1.f,-1.f,0.f,0.f};    // 示例真实 MV 为 currentUV - previousUV
dx11capture::NativeLayer layer(settings);
dx11capture::NativeHookScope hooks(layer);

// device、ctx 和 swap 是宿主的原始接口指针。
winrt::com_ptr<ID3D11PixelShader> ps;
winrt::check_hresult(ID3D11Device_CreatePixelShader(device, bytecode, bytes, nullptr, ps.put()));

// 在每帧相应的渲染阶段执行。
ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
ID3D11DeviceContext_PSSetShader(ctx, ps.get(), nullptr, 0);
ID3D11DeviceContext_Draw(ctx, 3, 0);
HRESULT hr = IDXGISwapChain_Present(swap, 1, 0);
auto status = layer.status();
```

- 首次非测试呈现建立跟踪关系，无法恢复先前的绘制。此后 `layer.device()`、`layer.context()`、`layer.swapChain()` 返回宿主原始对象。使用单一主交换链，其他交换链照常呈现。设备或主交换链重建时请新建实例。
- `Present1` 使用 `IDXGISwapChain1_Present1`，尺寸变化使用 `IDXGISwapChain_ResizeBuffers` 或 `IDXGISwapChain1_ResizeBuffers`。完整命令清单由 [GenerateForwarders.ps1](GenerateForwarders.ps1) 按本机 SDK 生成到 `NativeCommands.h`。经 SDK 的 C 接口提交时，可参考 [NativeSdkTest.cpp](NativeSdkTest.cpp)。
- 旧宿主仍可用 `NativeLayer(immediate, swap, settings)`，通过 `layer.device()`、`layer.context()`、`layer.swapChain()` 的基础版 COM 包装接口提交。此模式不需要 `NativeHookScope`。两种接入方式只选一种。

## 自动识别和优先级

1. 显式标记的主相机 DSV 和 MV RTV 组成完整的一对时优先。可调用 `dx11capture::tag(mainDSV, dx11capture::PlaneRole::CameraDepth)` 和 `dx11capture::tag(velocityRTV, dx11capture::PlaneRole::CameraMotion)`，也支持资源或视图上的精确调试名称。
2. [CameraInputs.h](../CameraInputs.h) 在 PS 或 CS 创建时用 DXBC 反射定位 `_CameraDepthTexture` 和 `_CameraMotionVectorsTexture`。两者均允许省略前导下划线。提交非零直接绘制或计算时从同一个着色器取出实际绑定的 SRV，在原资源复用之前复制。完整的一对优先于仅有深度的输入。不同的完整候选对冲突时放弃该输入路径。尺寸或 RG 格式相同不足以证明资源是 MV。
3. 缺少完整 MV 时，优先用标记的深度或匹配的深度 SRV。还可识别有相机矩阵证据、全视口、允许写深度的唯一主相机 DSV。须有连续两帧的有效相机历史才生成相机运动。
4. 首次成功采集几何数据前，外部显示保留窗口捕获。共享流建立后，缺少可靠几何数据时只发布颜色，接收端可回退到 NVOFA 或 HLSL。只有呈现返回 `S_OK` 才提交该帧，采集错误不会改写宿主的呈现结果。

对于反射已剥离的已知着色器，可预先调用 `settings.profile.set(dxbcId, motionSlot, depthSlot)` 并检查返回值。标识为 DXBC 文件头的 `DXBC` 后 16 字节，按文件顺序写成 32 个十六进制字符。槽位使用从零开始的 SRV 寄存器号，见[测试着色器](../CameraTest.hlsl)。这项配置只指定纹理绑定。

## 相机重投影

[CameraMotion.h](CameraMotion.h) 检查 VS、PS 和 CS 的常量缓冲反射表。需存在唯一、实际使用的单个 `float4x4` 世界到裁剪空间矩阵，识别名称包括 `unity_MatrixVP`、`_ViewProjection`、`ViewProjection`、`ViewProjectionMatrix` 和 `_ViewProjMatrix`。自动读取行列存储布局，默认数学约定为 `mul(VP, world)`。使用 `mul(world, VP)` 时设置 `settings.rowVectors = true`。支持不超过 64 KiB 的完整常量缓冲区，不处理 `SetConstantBuffers1` 子区间。多相机共用同一缓冲地址和偏移时，自动模式无法区分内容变化。

若反射缺失、相机多于一个或需要去抖动，首次呈现后在每帧主相机绘制前调用 `layer.setCamera(worldToClip, jitterX, jitterY)` 并检查返回值。显式输入使用按行存储的 `float[16]`，数学约定固定为 `mul(VP, world)`。传入与该帧设备深度一致的矩阵。抖动以像素表示，向右、向下为正，默认零。切镜头时在新帧提交矩阵和绘制前调用 `layer.resetHistory()`。尺寸变化、相机缺失和呈现失败会中断历史。

[Reproject.hlsl](Reproject.hlsl) 用 `previousVP × inverse(currentVP)` 将当前设备深度对应的裁剪坐标投到上一帧，再计算 `previousPixel - currentPixel + currentJitter - previousJitter`。反向 Z 直接使用原始深度，统一深度方向在打包时完成。越界、位于相机后方及矩阵不可逆的结果标为无效。相机运动直接输出像素，不套用真实 MV 的 `uv`、`motion` 设置。真实 MV 默认也是从当前指向上一帧的像素位移。UV 模式会按视口宽高缩放，再加像素偏移。

相机重投影假设世界坐标固定，无法还原移动角色、蒙皮、粒子和屏幕 UI 的独立运动。需要严格限定为真实 MV 时将 `settings.cameraFallback` 设为 `false`。

## 状态与限制

- `layer.status()` 中 `depthAvailable` 和 `cameraAvailable` 表示本帧发现的输入。`geometry` 表示几何帧已发布，`sampledInputs` 表示采用了配对 SRV，`cameraMotion` 表示采用了相机重投影。局部像素仍可能无效。`result == S_FALSE` 表示未发布或共享槽忙碌。
- 接收端需要同一流连续两帧几何数据才使用几何插帧。控制台 `Depth + MV` 包含相机重投影，具体来源看发布端状态。强制 `HLSL` 时跳过共享探测。
- 支持直接绘制、实例化绘制和直接计算调度。间接绘制、自动绘制或执行不透明命令列表的帧放弃几何插帧。仅有 UAV 的运动、纹理数组、MSAA 和尺寸不同的输入不在支持范围。颜色要求单采样 BGRA8 或 RGBA8 UNORM，深度及 MV 格式见[采集接口](../README.md)。
