# 原神 FPS 自定义上限、外部超分与插帧

## 下载即用 · Windows x64

在 [最新 Release](https://github.com/Suzunei/genshin-fps-unlimiter/releases/latest) 的 **Assets** 中下载文件名以 **`-win-x64.zip`** 结尾的压缩包。GitHub 自动生成的 Source code 压缩包需要自行编译。

1. 完整解压到可写目录，保留所有子目录。无需安装 Visual Studio 或 ReShade。
2. 用官方启动器进入游戏，选择小于桌面分辨率的窗口模式。
3. 想用 **QuickSRNet + RIFE 混合 4×**，双击 **`ai.cmd`**。想用 **FSR 1 + 常规 4×**，双击 **`external.cmd`**。两个入口任选其一，保留控制台并切回游戏。

v1.2.0 的 Windows x64 发布包已包含 TensorRT 运行库和预编译引擎，无需安装 Python、CUDA Toolkit、TensorRT 或 7-Zip。AI 便携版面向支持 CUDA 12 的 NVIDIA Ampere 及更新架构显卡（如 GeForce RTX 30 系及以后），混合插帧还需要硬件光流。请使用近期 NVIDIA 驱动。QuickSR 按游戏窗口客户区尺寸选择引擎，内置 **1280×720、1280×800、1366×768、1440×900、1600×900、1920×1080、2560×1440**。在 1080p 屏幕上推荐先试 1366×768。其他尺寸可以使用 FSR 1，或从源码生成对应引擎。

**Ctrl+Alt+F1** 切换常规与混合插帧，**Ctrl+Alt+F2** 切换超分后端，**Ctrl+Alt+F5** 切换 FSR 1 原生、2K、4K，**Ctrl+Alt+F7** 手动切换 4× 和 2×。首次启用 AI 时需要等待模型加载。左上角同时出现 **QSR 1.5×** 和 **AI 4×** 即为完整混合模式。

只用超分插帧时，无需运行 `start.cmd`。它是可选的[解帧启动器](#解帧启动器的使用方法)，需要关闭游戏并使用与客户端版本匹配的第三方后端。请先阅读[故障排查与边界](#故障排查与边界)。

## 项目说明

Windows 10/11 x64，兼容 Windows PowerShell 5.1 和 PowerShell 7。默认上限 **120 FPS**，可设置 **10–1000** 的整数。国服 `YuanShen.exe` 与国际服 `GenshinImpact.exe` 均可用。

脚本负责设置、下载校验与启动，实际解除 60 FPS 上限由 [z3lx/genshin-unlock](https://github.com/z3lx/genshin-unlock) 的原生后端完成。已固定并校验的版本为 **7.2.0**，适配原神 **7.2**；游戏更新后需要相应后端版本。没有使用写死的游戏内存地址。

## 外部超分与插帧

**已通过官方启动器进入游戏时，直接双击 `external.cmd`。** 这个入口使用独立的 Windows 程序，仅捕获原神窗口，不启动解帧后端，不加载游戏插件，不读取或改写游戏进程内存。无需管理员权限，也不依赖 `settings.json` 中的客户端路径或解帧后端版本。

1. 在原神中选择**窗口模式**，把窗口设得比桌面小。1080p 屏幕建议先试 1600×900 或 1280×720，游戏内设为 60 FPS，尽量保持稳定。只调低游戏内渲染精度不会缩小捕获窗口。
2. 双击 `external.cmd`，保留控制台，切回原神并进入场景。默认同时启用空间超分与插帧。在游戏内唤出鼠标或打开菜单时，超分和插帧继续运行，倍率保持不变。切换应用或最小化游戏时自动暂停。游戏回到前台时覆盖层会恢复显示。显示期间每隔约 50 毫秒检查一次窗口顺序，发现原窗口挡住画面时自动将覆盖层移回上方，输入焦点仍留给游戏。
3. 以控制台显示的实际快捷键为准。**Ctrl+Alt+F5** 切换超采样，被占用时改用 **Ctrl+Alt+F3**。插帧时按 **Ctrl+Alt+F7** 在 4× 和 2× 之间切换，被占用时改用 **Ctrl+Alt+F6**。**Ctrl+Alt+F8** 暂停或恢复，被占用时改用 **Ctrl+Alt+F9**。**Ctrl+Alt+End** 退出外部显示，被占用时改用 **Ctrl+Alt+F10**。快捷键全部不可用时，程序仍会正常启动，可切到其他窗口暂时隐藏，关闭控制台即可退出。游戏窗口关闭后程序也会退出。每 5 秒控制台打印一次源帧、生成帧和提交帧的速率。提交帧率不代表实际显示帧率或游戏逻辑帧率。开启插帧后，控制台还会列出这一段时间内跳过的重复帧数（WGC repeats）和最近一次提交的刷新周期数（sync）。

| 参数 | 效果 |
| --- | --- |
| `-ExternalDisplay Both` | 放大到当前显示器并插帧，独立入口默认值 |
| `-ExternalDisplay Scale` | 只超分，默认 FSR 1，可在启用 QuickSR 的构建中切换 |
| `-ExternalDisplay FrameGen` | 默认只插帧，保持原游戏窗口大小和位置 |
| `-ExternalDisplay Off` | 关闭随解帧启动的外部显示，原启动器默认值 |
| `-FrameMultiplier 2` 或 `-FrameMultiplier 4` | 指定本次启动的插帧倍率，默认 4×，适用于 `Both` 和 `FrameGen` |
| `-Upscaler FSR1` 或 `-Upscaler QuickSR` | 指定本次启动的超分后端。`external.cmd` 默认 FSR1，`ai.cmd` 默认 QuickSR |

```powershell
# 独立使用，连接唯一一个已运行的原神客户端，不保存参数
.\fps-unlock.ps1 -Mode External -ExternalDisplay Both
.\fps-unlock.ps1 -Mode External -ExternalDisplay FrameGen

# 可选，解帧后端与游戏版本兼容时，配置 start.cmd 随游戏启动外部显示
.\fps-unlock.ps1 -Mode Configure -Fps 60 -ExternalDisplay Both
# 取消随游戏启动，帧率上限可另用 -Fps 调回
.\fps-unlock.ps1 -Mode Configure -ExternalDisplay Off
```

### 可选的 QuickSRNet Small 1.5×

在 **Both** 或 **Scale** 下按 **Ctrl+Alt+F2** 切换 FSR 1 和 QuickSRNet，备用键为 **Ctrl+Alt+F11**。左上角的 **QSR 1.5×** 表示超分倍率，下面的 4× 或 2× 是插帧倍率，仍由 **Ctrl+Alt+F7** 独立控制。FSR 1 的原生、2K、4K 档位会保留，使用固定倍率的 QuickSR 期间不响应超采样切换。首次切换需等待 TensorRT 初始化。缺少匹配的引擎或推理失败时，程序会说明原因并继续用 FSR 1，插帧倍率不变。

使用 [Qualcomm 官方 Small 1.5× 权重](https://github.com/quic/aimet-model-zoo/blob/develop/aimet_zoo_torch/quicksrnet/model/model_cards/quicksrnet_small_1.5x_w8a8.json)。外部程序在 GPU 上将原始帧转换为 FP16，经 TensorRT 放大一次，再用源分辨率的光流或几何数据在高分辨率下插帧。1366×768 对应 2049×1152，最后缩到 1080p 屏幕的等比例视口。模型处理完整画面，包括游戏文字。单帧模型在运动时可能闪烁，建议用同帧截图和实际移动画面共同评估。

**从源码启用**　需要支持 CUDA 12 的 NVIDIA 显卡和驱动、x64 Python 3.12（含 pip）、VS C++ x64 编译工具和 Windows SDK。关闭外部显示后，在项目根目录运行下面的命令。首次下载和编译需要数 GB 空间。Python 包、预训练权重、SDK 文件和本机引擎均保存在 `work`。使用 AI 便携版时可跳过构建。

```powershell
.\external\quick\Setup.ps1 -Python python
.\external.cmd -Upscaler QuickSR -FrameMultiplier 4
# 另加一个偶数宽高的游戏窗口尺寸
.\external\quick\Setup.ps1 -Python python -PlansOnly -Sizes 1536x864
# 自检使用 1366x768 引擎
.\work\external\ExternalDisplay.exe --test-quick
```

默认生成 1280×720、1366×768、1600×900 和 1920×1080 四个静态引擎。使用本机生成的可信计划，换显卡或 TensorRT 版本后重新构建。运行时无需 Python。可以给 `ExternalDisplay.exe <PID> Both Auto 4` 追加 `--quick` 直接使用 AI，或在新的空工作目录中追加 `--compare-quick` 测试 FSR、QuickSR、QuickSR、FSR 四段，每段预热后约 6 秒。窗口小于屏幕时 FSR 采用原生档，1080p 同分辨率时采用 2K 档，避免 1:1 跳过 FSR。对比会在本机写出同一帧的 source.png、fsr.png、quick.png，可能包含游戏 UID。测试结束后保留手动控制。常规启动不保存截图。

### 实验性 RIFE 混合插帧

便携版双击 `ai.cmd` 即可。从源码构建时，在上面的 TensorRT 构建环境中额外准备 7-Zip，关闭外部显示后执行以下命令。

```powershell
.\external\quick\Setup.ps1 -Python python -Hybrid
.\external.cmd -Upscaler QuickSR -MotionBackend Hybrid -FrameMultiplier 4
```

**Ctrl+Alt+F1** 切换常规与混合插帧，备用键 **Ctrl+Alt+Insert**。**Ctrl+Alt+F2** 单独切换超分，**Ctrl+Alt+F7** 单独切换插帧倍率。左上角 **AI 4×** 表示混合插帧，**AI 2×** 表示仅生成 AI 中间帧。没有按性能自动降倍率的逻辑。混合模式需要支持 NVOFA 的显卡。仅共享接口有连续有效深度和运动矢量时，几何插帧仍优先。

模型来自 [vs-mlrt 的 RIFE 4.22 Lite ONNX 导出](https://github.com/AmusementClub/vs-mlrt/releases/tag/external-models)，使用 `rife_v2` 版本。构建时校验归档和 ONNX 文件的 SHA-256。程序在 512×288 上运行 [RIFE](https://github.com/hzwer/Practical-RIFE) 的四阶段网络，预测从中间时刻回到两个端点的位移和混合权重，再用 D3D11 采样高分辨率端点合成 ½ 帧。4× 下，NVOFA 分别对前后半段估计运动，生成 ¼、¾ 帧。2× 下跳过这两次光流。快速运动、细线、透明特效与遮挡边缘仍可能出现重影。模型加载或推理失败时保留常规插帧及所选倍率。

运行 `work\external\ExternalDisplay.exe --test-hybrid` 可用 1366×768 的本机引擎检查平移时序、静态区域、推理次数和后端恢复。要实测，退出已有外部显示，在空目录运行 `ExternalDisplay.exe <PID> Both Auto 4 --compare-hybrid`，使用程序的完整路径。固定 QuickSR，依次采样混合、NVOFA、NVOFA、混合，每段约 6 秒。仅对照模式写出同一对原始帧生成的 `hybrid.png` 和 `nvofa.png`，可能包含 UID。完成后仍处于混合模式。

### 光流与回退

双击 `external.cmd` 即可使用默认的 `Auto`。控制台出现 `Motion: NVOFA 4x4` 表示已初始化 NVIDIA 硬件光流。若渲染端主动共享了同帧颜色、深度和 MV，优先使用几何数据。命令行的 `-MotionBackend` 只影响本次启动，在 `Both` 和 `FrameGen` 下生效。切换前请退出上一次外部显示，游戏可以保持运行。

| 参数 | 选择方式 |
| --- | --- |
| `Auto` | 依次使用共享深度与 MV、NVOFA、HLSL。NVOFA 优先选择 4×4 网格，不支持时尝试 2×2 或 1×1 |
| `Hybrid` | 用 RIFE 生成中间帧，4× 时由 NVOFA 生成另两张插帧，支持独立切换超分后端 |
| `NVOFA2x2` | 仍优先使用共享深度与 MV，回退到 NVOFA 时优先用更密的 2×2 网格，开销通常更高 |
| `HLSL` | 强制使用窗口捕获和 8×8 多尺度块匹配，跳过共享和硬件光流 |

```powershell
.\external.cmd -MotionBackend NVOFA2x2
.\external.cmd -MotionBackend HLSL
```

两种 NVOFA 模式都通过 [NVIDIA Optical Flow API](https://docs.nvidia.com/video-technologies/optical-flow-sdk/nvofa-programming-guide/index.html) 读取两张独立的亮度纹理，在一次调用中输出前向和反向光流以及各自的匹配代价。着色器在中间帧位置分别反推前后帧的采样位置，再检查往返误差、投影是否越界、匹配代价和颜色差。只有一个方向可信时采用这一侧的样本，两个方向都不可靠时保留当前帧像素，避免把遮挡前后的不同物体叠在一起。

显卡或驱动不支持、初始化失败、光流执行出错时，程序会在控制台说明原因并切到 HLSL。执行出错时会用已经捕获的这对画面继续处理。分辨率改变或下一次启动时会按参数重新选择。运行时只从系统目录加载驱动自带的 `nvofapi64.dll`，无需单独安装 CUDA 或下载 DLL。

### D3D11 跨进程帧共享

自有或获授权的渲染程序可以按[采集和发布示例](external/dx11/README.md)接入。接收端会按目标窗口进程号自动查找发布端。控制台出现 `Source: D3D11 shared color` 后，每 5 秒分别统计由深度与 MV、NVOFA 和 HLSL 生成的帧数。采集层的单进程自检仍可通过 `.\external\Build.ps1 -TestLayer` 单独运行。

- 连续两帧都有有效几何数据时，使用当前帧 MV 和两帧深度生成中间帧。缺少几何数据或帧号跳跃时，使用同一共享来源的两张颜色帧进行光流插帧。
- 没有发布端、分辨率或显卡不匹配、共享流关闭或超过 80 ms 未更新时，恢复窗口捕获。切换来源会清空插帧历史，首帧直接显示。
- [原生 DX11 采集层](external/dx11/native/README.md) 从主交换链首次 `Present` 取得设备和即时上下文，优先采集深度和真实 MV，缺少 MV 时可用深度和连续两帧的相机矩阵估算静态场景运动。提供独立 DX11 样例的运行时 Hook 和原有的编译期接口。样例首次构建后可单独更新观察器 DLL，无需重编宿主或加载 ReShade。
- [DX11 采集插件](external/dx11/hook/README.md) 在允许插件的 ReShade 宿主中使用公开的 `DEPTH` 和 DX11 回调。插件可从像素或计算着色器识别 MV 输入，反射信息被剥离时支持为已知着色器配置槽位。没有给原神客户端安装发布端，仅运行 `external.cmd` 时仍走窗口捕获与光流路径。
- 使用 `Both` 或 `FrameGen` 和默认的 `Auto`。控制台的 `Depth + MV` 计数大于零才说明几何插帧生效。FSR 1 只放大颜色，深度和 MV 由插帧阶段使用。

### 左上角帧率统计

外部显示启用时，左上角在最终画面上叠加一块半透明面板，文字不参与超分和运动估计。打开带光标的游戏菜单时面板保持显示，切回桌面或暂停时随外部显示隐藏。

- **原始 FPS** 统计外部程序每秒接收并用于显示的源帧。窗口插帧模式会先剔除画面相同的重复帧。该值可能与游戏内部的渲染帧率存在差异。
- **显示 FPS** 使用外部交换链的 DXGI 显示计数，包含已显示的原帧和生成帧。当驱动不提供连续有效的统计时，第二列以琥珀色显示 **提交 FPS**，仅代表成功提交的频率。短横线表示还在采样。
- **采样档位和倍率** 显示当前生效的原生、2K 或 4K 档位及手动选择的 2× 或 4×，仅放大时显示 1×。切换后，下一次绘制面板时就会更新倍率。帧率约每 250 毫秒更新一次，取最近约一秒的平均值。

### 手动切换超采样

**Ctrl+Alt+F5** 按原生 → 2K → 4K → 原生循环。每次启动默认原生。超采样与插帧倍率互相独立，切换时保留原始帧历史、光流和光标映射。暂停和恢复后仍使用所选档位。

| 档位 | 16∶9 下的中间分辨率 | 在 1080p 显示器上的处理 |
| --- | --- | --- |
| 原生 | 实际输出画面大小 | 保留原有的 FSR 1 放大，输入与输出相同时 1∶1 显示 |
| 2K | 2560×1440 | FSR 1 放大后按像素覆盖面积降采样，最后锐化 |
| 4K | 3840×2160 | 同上，降到 1920×1080 时每 2×2 个像素合成一个输出像素 |

即使游戏输入已经是 1080p，也可以切到 2K 或 4K。上述尺寸只用于外部程序的中间纹理，不改变游戏内部渲染尺寸或屏幕分辨率。非宽屏画面按比例适配。若目标不大于实际输出画面，会保持原生输出。更高档位会增加 GPU 工作量，细线可能更平滑，小字也可能变软。

### 手动切换插帧倍率

`Both` 和 `FrameGen` 默认固定 4×。若要直接以 2× 启动，请在项目目录运行 `.\external.cmd -FrameMultiplier 2`。运行中按 **Ctrl+Alt+F7** 切换倍率。暂停、切换窗口、帧率波动和负载变化都会保留当前选择。退出后不保存倍率，下次启动时可再次指定。

每对有效源帧只估算一次运动。4× 在 25%、50%、75% 处各生成一帧，再显示当前原帧。2× 只生成 50% 处的一帧。三张生成帧共享同一对原始画面。FSR 1 负责空间放大，插帧由本项目的着色器完成。

控制台 `Pairs: 4x=… 2x=… real-only=…` 分别统计本周期内完成的 4× 和 2× 源帧对，以及单独显示的原帧数。NVOFA 的 `4x4` 指光流网格尺寸。

### 放大时操作菜单

放大模式下，[光标显示层](external/MenuPointer.h) 将游戏客户区内的系统光标映射到放大后的画面，保留黑边偏移和光标热点。光标独立于插帧和超分，静止菜单中移动光标不会计入游戏帧数。实际点击和拖动仍由原游戏窗口接收。

指针在前台游戏画面内显示期间，程序临时隐藏原位置的系统光标，并在游戏未自行限制鼠标时将移动范围限制到原窗口客户区。收起光标、暂停、切换窗口或退出时会释放程序设置的限制。若系统不允许隐藏原光标，可能同时看到原光标和映射后的光标。需要操作桌面时，可切换窗口或使用控制台提示的暂停快捷键。

### 重复帧与显示间隔

窗口合成器可能多次送来同一张游戏画面。开启 `Both` 或 `FrameGen` 后，[GPU 比较着色器](external/CheckFrame.hlsl) 逐像素比较相邻窗口帧的 RGB，忽略 Alpha，只读回一个 4 字节的变化标记。同步读回可能等待 GPU。相同画面不会更新插帧时钟或触发光流。窗口连续约一秒只收到相同图像时，程序会单独刷新一次面板，将帧率归零。纯放大和共享纹理输入跳过这项检查。画面长时间静止时源帧统计会降低。

[显示节奏控制](external/Pacing.h) 用最近最多 12 个有效间隔估算源帧率。游戏稳定在 60 FPS、屏幕为 240 Hz 时，4× 的目标是每 4.17 毫秒一帧。2× 每 8.33 毫秒一帧。暂停、切换帧来源或时间戳断开后重新建立历史。

首帧、源帧时间戳未递增或间隔超过 80 毫秒时，只显示当前原帧。下一对有效源帧会继续按所选倍率插帧。

### 画面和性能限制

- [Windows Graphics Capture](https://learn.microsoft.com/en-us/windows/win32/api/windows.graphics.capture.interop/nf-windows-graphics-capture-interop-igraphicscaptureiteminterop-createforwindow) 捕获最终画面。Direct3D 11 在 GPU 上处理，DirectComposition 用不抢焦点、鼠标穿透的覆盖层显示。支持 Windows 10 2004 及以上、Windows 11、x64、D3D11 功能级别 11.0，建议使用 SDR。系统可能显示捕获边框。
- 空间超分使用 [AMD FSR 1 的 EASU 和 RCAS](https://github.com/GPUOpen-Effects/FidelityFX-FSR/tree/a21ffb8f6c13233ba336352bdff293894c706575)。仅在窗口宽高均小于屏幕时将窗口画面放大到桌面，宽高比不同时保留黑边。可单独选择超采样。
- 窗口捕获模式从最终画面估算运动，无法取得引擎深度或几何运动矢量，和原生 FSR 3 帧生成有区别。界面文字、快速转身、遮挡和粒子附近可能有重影，等待下一帧也会增加延迟。可换成 `Scale`。
- 60 FPS 游戏在 120 Hz 或 165 Hz 显示器上建议选 2×，在 240 Hz 显示器上可尝试 4×。刷新率或性能不足时，实际显示帧率可能低于目标，输入延迟也可能增加。此时可手动切换到 2×。生成帧只改变显示效果，游戏逻辑和输入采样率保持原样。
- 没有画面时先确认原神在前台、已进入场景且系统允许窗口捕获。游戏自己绘制的光标已经包含在捕获画面中。若遇到光标错位，可用暂停快捷键临时操作原窗口。捕获失败时返回普通游戏窗口。

### 编译与验证

已生成的本机程序位于 `work\external\ExternalDisplay.exe`，无需另装运行库。此目录已由 Git 忽略。从源码首次使用时脚本会调用 `external\Build.ps1`，需要 Visual Studio 2022 的 C++ x64 工具及 Windows SDK（包含 FXC、C++/WinRT）。如 Visual Studio 安装位置已移动，可传入 `-VsRoot` 指定包含 `VC` 的安装目录。更新外部显示源码后手动重新构建。

```powershell
.\external\Build.ps1
.\fps-unlock.ps1 -Mode ExternalTest
# 可选的完整自检短暂显示两个测试窗口，只捕获程序自身的测试图案
.\external\Test.ps1 -Window
# 要求真实硬件光流成功执行，同时验证双向矢量、遮挡、模拟执行失败后的回退
.\external\Test.ps1 -RequireNvofa
# 双进程共享、深度遮挡、断流和恢复测试，不需要运行游戏
.\external\Test.ps1 -SharedFrames
# 单独构建原生 DX11 静态库，不使用 ReShade
.\external\Build.ps1 -Native
# 验证原始交换链、相机重投影、兼容包装接口和双进程插帧
.\external\Build.ps1 -TestNative
# 直接验证已构建样例的运行时 Hook、跨进程像素和 DLL 卸载
.\external\dx11\native\lab\RunLab.ps1
# 离线验证未改动的 NVIDIA NGX DX11 示例录制，查看 work\replay\Inspect.html
.\external\dx11\native\replay\RunReplay.ps1
# 只重建观察器和读回程序并复测。新工作目录首次使用时先单独运行 -LabHost
.\external\Build.ps1 -TestLiveNative
# 独立验证 DX11 采集插件。使用模拟的 ReShade SDK 宿主和真实 D3D11 纹理
.\external\Build.ps1 -TestHook
# 本机已配置的独立 ReShade 运行时，自动发现无标签的运动纹理并验证共享数据
.\work\reshade-test\RuntimeTest.exe --camera
```

`external\fsr1\` 包含上面链接所指 AMD 版本的两个原始头文件和 [MIT 许可](external/fsr1/license.txt)。[NVIDIA 光流 SDK 5.0 的两个接口头文件](https://github.com/jp7677/dxvk-nvapi/tree/c20e78d11e72e101786868ae134fd8e5dd889299/inc/nvofapi) 放在 `external\nvof\` 中，各自保留 NVIDIA 的 MIT 许可。着色器编译进 EXE，运行时无需联网。

### 本机三档实测

可选的 `--compare` 只在明确指定时启用。以下命令对前台游戏窗口做两轮正反顺序测试，每段预热后记录约 6 秒，固定 4× 插帧。先退出已有外部显示。开始后切回游戏，保持镜头、菜单和分辨率不变。完成后回到原生档，快捷键仍可使用。

```powershell
$exe = (Resolve-Path .\work\external\ExternalDisplay.exe).Path
$game = Get-Process -Name YuanShen,GenshinImpact -ErrorAction SilentlyContinue
$dir = New-Item -ItemType Directory -Path (Join-Path .\work ([guid]::NewGuid().ToString('N')))
Push-Location $dir.FullName
try { & $exe $game.Id Both Auto 4 --compare } finally { Pop-Location }
```

当前测试目录会保存同一源帧三种输出的 PNG，可能包含游戏 UID。正常启动不会保存图片。`RENDER` 是离屏画面后处理 GPU 时间，`BENCH` 是实时源帧率、提交帧率、DXGI 显示计数速率及相邻源帧完成时间的间隔。显示计数无效时记为 -1。

### 构建便携版

在项目根目录中运行以下命令，用 `-BackendArchive` 指定[固定版本的上游原始压缩包](https://github.com/z3lx/genshin-unlock/releases/download/7.2.0/mod.zip)。若 `cache` 下已有校验通过的 `mod-7.2.0.zip`，可以省略这个参数。

```powershell
.\Package.ps1 -Version v1.2.0 -AI -Python python -BackendArchive 'D:\Downloads\mod.zip'
```

打包 AI 版前先运行 `external\quick\Setup.ps1 -Hybrid` 准备依赖。打包脚本使用 [TensorRT 的 AMPERE_PLUS 硬件兼容模式](https://docs.nvidia.com/deeplearning/tensorrt/10.x.x/inference-library/version-compatibility.html) 重新生成引擎，校验模型输入输出并运行混合自检。`-PortablePlans` 可指定之前由自己构建的兼容引擎目录。请仅使用可信的本地引擎。省略 `-AI` 则生成基础版。

脚本单独编译外部显示程序，核对上游发布包的 SHA256，并将 Windows x64 ZIP 与校验文件写入 `work\releases`。可用 `-VsRoot` 指定编译工具目录。打包不会覆盖正在运行的显示程序，也不会复制游戏路径、个人配置或测试记录。

## 解帧启动器的使用方法

从 GitHub 克隆或下载本仓库后，无需复制配置示例；没有 `settings.json` 时脚本自动使用默认配置，成功启动或保存设置后会生成该文件。便携版附带已校验的上游原始发布包，首次启动可从包内安装后端。从源码启动且没有本地缓存时，需要访问 GitHub 下载后端。源码仓库不包含本机配置、缓存或上游二进制。

1. 先正常关闭原神。
2. 双击本目录的 **start.cmd**。
3. 输入帧率上限，例如 `144`，或直接回车使用上次设置。
4. 脚本优先从米哈游启动器注册表查找客户端；找不到时，输入 **YuanShen.exe / GenshinImpact.exe** 的完整路径。也可以输入只包含其中一个客户端的游戏目录。不要选择 `launcher.exe`。
5. 启动时允许 Windows 的管理员提示；进入游戏后关闭游戏内垂直同步，并用帧率计检查实际 FPS。

脚本目录可以包含中文和空格。无需安装 Python 或 .NET。`start.cmd` 的执行策略设置仅作用于本次 PowerShell 进程，不会修改系统执行策略。

## 命令行

在此目录打开 PowerShell。第一次指定客户端路径，以后会记住：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\fps-unlock.ps1 -Fps 144 -GamePath 'D:\Games\Genshin Impact game\YuanShen.exe'
```

只保存上限，不启动游戏、不请求管理员权限：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\fps-unlock.ps1 -Mode Configure -Fps 165
```

使用保存的设置启动，不再显示输入提示：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\fps-unlock.ps1 -NonInteractive
```

查看配置和后端文件校验结果：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\fps-unlock.ps1 -Mode Status
```

可选：切到其他窗口时降至 10 FPS；此选项默认关闭，开启后记住设置。关闭时传入 `-BackgroundThrottle:$false`。

```powershell
.\fps-unlock.ps1 -Mode Configure -Fps 144 -BackgroundThrottle
.\fps-unlock.ps1 -Mode Configure -BackgroundThrottle:$false
```

**修改设置或更新后端前，请关闭游戏。** 配置文件会被插件持有；脚本避免在游戏运行时替换它们。设置将在下次通过本脚本启动时应用。

## 下载、离线安装和更新

首次启动缺少后端时，优先检查随包提供的缓存。没有匹配的缓存时会从原作者 GitHub 发布地址下载。安装前验证发布包 SHA256，每次启动再验证 `loader.exe` 和 `plugin.dll` 的文件哈希。

已核对的 [7.2.0 发布页](https://github.com/z3lx/genshin-unlock/releases/tag/7.2.0) 与 [mod.zip 下载](https://github.com/z3lx/genshin-unlock/releases/download/7.2.0/mod.zip)，SHA256 来自 [GitHub 发布资产](https://github.com/z3lx/genshin-unlock/releases/expanded_assets/7.2.0)：

```text
188b1b71c500a5e87d2b01e2de2d4efe6da99fd9119a7430a862cbf5ea9b8910
```

网络不通时，手动下载上面的 `mod.zip`，然后离线安装；这一步只解压和校验，不运行游戏：

```powershell
.\fps-unlock.ps1 -Mode Install -BackendArchive 'C:\Users\你的用户名\Downloads\mod.zip'
```

游戏更新后，获取原作者最新稳定版，仍要求 GitHub 提供 SHA256：

```powershell
.\fps-unlock.ps1 -Mode Update
```

`Install` 安装本文固定的 7.2.0，`Update` 获取最新稳定版；新版如果改变配置接口，包装脚本也可能需要调整。安装保留其他版本目录，成功后才更新 `backend.json`。不要混用不同版本的 EXE 和 DLL。

## 文件

- `fps-unlock.ps1`：入口脚本。
- `FpsUnlock.Core.ps1`：配置、哈希校验、后端安装与版本检查。
- `start.cmd`：解帧启动入口。
- `external.cmd`、`external/`：独立显示入口、原生代码、着色器、构建脚本和测试。
- `settings.example.json`：默认配置示例，可按需复制成 `settings.json`。
- `settings.json`：本地生成的帧数、客户端路径、后台节流和外部显示设置，不提交到 Git。
- `backend.json`：当前后端版本与文件哈希。
- `backend/<版本>/`：解帧后端及生成的配置文件。
- `cache/`：已校验的原作者发布包。
- `THIRD_PARTY_LICENSE.txt`：原作者 MIT 许可证。

`backend.json`、`backend/` 与 `cache/` 也由脚本在本地生成，已加入 `.gitignore`。

额外的 FOV 功能默认关闭；上游没有“禁用快捷键”的配置值，因此相关键改为通常不在键盘上的 F24/F23/F22，避免方向键误触。显示模式、分辨率和手机 UI 使用游戏原有设置。后台节流默认关闭。

## 故障排查与边界

- **仍然只有 60 FPS**：确认通过脚本启动、游戏内垂直同步已关闭，并检查显卡驱动、RTSS 等是否另有限帧。设定上限并不保证硬件能达到该帧数。
- **版本不兼容**：运行 `-Mode Update`。如果上游尚未适配当前游戏版本，等待更新。脚本不会绕过版本检查。
- **文件缺失或校验失败**：用 `-Mode Install` 重新安装固定版本，或用 `-Mode Update` 安装最新稳定版。
- **下载失败**：使用上面的离线安装。脚本不会关闭 TLS 证书校验，也不会自动关闭安全软件；若安全软件阻止了后端，请自行核实来源。
- **已检测到游戏进程** 仅代表进程启动，不能据此确认解帧成功。实际 FPS 需要在游戏中验证。仅解帧时加载器完成后即可关闭脚本窗口。启用外部显示时请保留控制台。
- 插件会在运行时修改游戏行为，不改写客户端安装文件；这是第三方功能，原作者也提示可能违反游戏条款并存在账号风险，[见原项目说明](https://github.com/z3lx/genshin-unlock#disclaimer)。

外部显示自检覆盖快捷键冲突、旧配置、静止画面、已知位移、固定 HUD、切场、超分、窗口捕获、覆盖层被遮挡后的恢复、焦点保持和覆盖层输出。原神内的画质、输入延迟和实际显示帧率仍需实机验证。
