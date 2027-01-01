# DX11 采集插件

[FrameBridge.cpp](FrameBridge.cpp) 使用 ReShade 公开的 DX11 回调捕获深度和运动矢量。它在创建着色器时解析输入槽位，在绘制或计算调度时复制 MV，再通过 [FramePublisher](../FramePublisher.h) 把同帧的颜色、深度和 MV 交给[接收器](../../FrameReceiver.h)。供允许插件的 D3D11 程序使用。插件本身不负责加载到其他进程，也不会修改客户端、注入 DLL、绕过深度限制或反作弊。

没有在原神客户端中验证这些回调。能否取得主场景深度和运动矢量取决于宿主是否允许插件、是否输出这些数据以及能否识别输入。仅运行 `external.cmd` 不会加载此插件。[ReShade 官方说明](https://reshade.me/)提到多人游戏中深度访问会自动禁用。宿主不提供深度时，插件关闭共享流，外部显示继续使用窗口捕获。

## 构建与验证

在项目根目录执行。常规外部显示和原有采集自检不需要 ReShade SDK。插件构建使用 [ReShade v6.9.1 官方头文件](https://github.com/crosire/reshade/tree/564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a/include)，API 21，许可证见 [ReShade-LICENSE.md](ReShade-LICENSE.md)。本机 SDK 放在 Git 忽略的 `work\reshade-sdk` 目录。其他环境可用 `-ReShadeSdk` 指定包含 `reshade.hpp` 的 SDK 目录。

```powershell
# 仅构建插件与配套效果文件
.\external\Build.ps1 -Hook -VsRoot 'H:\C++'
# 构建插件、测试宿主并运行双进程测试
.\external\Build.ps1 -TestHook -VsRoot 'H:\C++'
# 已构建后，重跑离屏测试
.\work\hook\FrameBridgeTest.exe
```

`-TestHook` 需要有前台窗口的交互式桌面会话。测试宿主模拟 SDK 回调和资源提供方，加载实际构建的插件，使用独立创建的 DX11 纹理。测试只检查前台句柄，不会采集桌面或游戏。另一进程运行项目的共享接收器、插帧和 FSR 放大。覆盖插件注册与卸载、显式 MV、带标记的目标、目标被清空后副本保持、同格式干扰项、候选冲突、深度撤销、重载、跳帧和算法回退。测试主动模拟一次 NVOFA 失败，以验证 HLSL 接管。此测试不包含真实 ReShade 运行时或游戏。

## 本机 ReShade 运行时验证

本机独立测试目录为 `work\reshade-test`，包含从 [ReShade 官网](https://reshade.me/)取得的 6.9.1 完整插件版运行时、FrameBridge 测试副本和配置。完整插件版运行时未签名。文件仅供 [RuntimeTest.cpp](RuntimeTest.cpp) 创建的本地 DX11 测试程序使用。未向原神客户端安装运行时，也未修改游戏目录。

```powershell
# 自动加载插件，验证无标签的像素及计算着色器输入
.\work\reshade-test\RuntimeTest.exe --camera
# 只检查 ReShade 自动搜索和加载插件
.\work\reshade-test\RuntimeTest.exe --autoload
# 测试程序主动注册插件，验证已知纹理和缺失时的行为
.\work\reshade-test\RuntimeTest.exe --probe
# 如需重新编译测试程序
.\external\Build.ps1 -RuntimeTest -VsRoot 'H:\C++'
```

`--camera` 使用真实运行时自动加载插件。测试窗口通过普通 DX11 绘制生成深度、MV 和同格式干扰纹理，不设置资源标签，不主动绑定插件语义。运行时负责选择深度。测试分别使用[像素和计算着色器](../CameraTest.hlsl)读取 MV，在呈现前清空原纹理，再用同一显卡上的另一个 DX11 设备验证位移 (−8, +4) 像素、深度 0.25 以及缺少 MV 时的回退。此测试要求测试窗口处于前台，测试配置使用 `RESHADE_DEPTH_INPUT_IS_REVERSED=0`。

`--autoload` 只检查自动加载和模块路径。`--probe` 使用官方显式集成接口主动绑定合成的深度与 MV，随后依次移除 MV 和深度，验证降级为仅颜色与关闭共享。测试结果不代表游戏提供这些资源。

程序每次运行会更新本地 `ReShade.log`。本机安装目录保留了两种测试的首轮日志 `autoload.log` 和 `probe.log`。测试使用该目录内的独立插件副本，重新编译插件不会自动替换测试副本。运行时、插件副本和测试输出位于 Git 忽略的 `work` 内，`-RuntimeTest` 只重新编译测试宿主。

更新本地测试副本时，先退出测试程序并构建插件，再在仓库根目录执行

```powershell
Copy-Item .\work\hook\FrameBridge.addon64 .\work\reshade-test\Bridge\
Copy-Item .\work\hook\FrameBridge.fx .\work\reshade-test\Effects\
```

## 宿主约定

允许使用 ReShade 插件的 DX11 程序可通过其公开插件机制加载 `work\hook\FrameBridge.addon64`，并让效果运行时加载同目录的 `FrameBridge.fx`，保持效果开启。该效果仅写入一个私有的 1×1 纹理。外部显示根据目标窗口进程号发现共享流。使用 `FrameGen` 或 `Both` 模式及 `Auto` 后端，强制 `HLSL` 时跳过共享探测。

1. 仅处理前台 DX11 窗口的即时命令列表。颜色取自当前 SDR 交换链，支持 BGRA8 或 RGBA8 UNORM。深度、MV 与颜色需同设备、同尺寸、单采样、非数组且视图从 mip 0 开始。
2. 只从 `FrameBridge.fx` 的 `DEPTH` 语义读取宿主提供的深度。深度方向由 `RESHADE_DEPTH_INPUT_IS_REVERSED` 控制，缺省按 1 处理。插件不扫描原始 DSV。宿主选择的深度必须来自主相机。
3. 优先读取宿主逐帧提供的 `FPS_MV_PIXELS` 语义。它是本项目的接口约定，单位为像素，方向从当前帧指向上一帧，向右、向下为正。宿主需要在数据无效时移除绑定。仅声明语义不会生成引擎运动矢量。
4. 没有显式 MV 时，查找名为 `_CameraMotionVectorsTexture` 或 `CameraMotionVectorsTexture` 的着色器输入或带有该调试标签的渲染目标。只接受 RG16F、RG32F 或 RG16_SNORM。按 `currentUV - previousUV` 解码，默认原点在左上，可通过 `FPS_BRIDGE_FLIP_UV_Y=1` 调整 Y 方向。实际方向与单位需要和渲染器一致。
5. [着色器识别](../CameraInputs.h) 在 `init_pipeline` 时记录反射得到的槽位。在非零的直接绘制或 Dispatch 时重新检查当前着色器和实际绑定的 SRV。只有 UAV 写入且没有后续 SRV 读取、间接调用和延迟命令列表不受支持。同一帧中出现多张不同的候选运动纹理时，放弃自动采集的 MV。

### 着色器没有反射表时

可以在允许插件的宿主中，为一个已确认的 PS 或 CS 设置精确匹配。将下列示例中的标识和槽位替换为实际值，写入该宿主的 `ReShade.ini` 后重新启动宿主。例子中的标识仅演示格式，未预设任何原神着色器。

```ini
[FrameBridge]
MotionShader=00112233445566778899aabbccddeeff
MotionSlot=11
```

`MotionShader` 是编译后 DXBC 文件中偏移 4 到 19 的 16 字节，按原始顺序写成 32 个十六进制字符。`MotionSlot` 是着色器采样 MV 的 SRV 寄存器号，范围为 0–127，例如 t11 填 11。这个值与写入 MV 的 MRT 槽位无关。配置不启用深度访问。只有标识匹配时才使用配置的槽位，其他着色器照常依赖反射。模拟 SDK 测试用 `/Qstrip_reflect` 编译计算着色器来验证此路径。

### 判断是否生效

若 `ReShade.log` 中出现 `waiting for public DEPTH`，说明此时未取得公开深度。出现 `DEPTH bound, no compatible depth/MV pair` 表示已取得深度绑定，但连续 120 帧未能组成可用数据。请检查分辨率、格式和着色器实际使用的运动纹理。

首次获取有效几何数据后，插件开始发布。若后续仅缺 MV，则发布同帧颜色供光流使用。深度不可用、焦点丢失、效果关闭或运行时销毁时停止发布。从未取得有效数据时保持原有窗口捕获。外部显示每 5 秒输出 `Depth + MV`、`NVOFA` 和 `HLSL` 计数，只有 `Depth + MV` 大于零才能确认几何插帧实际执行。
