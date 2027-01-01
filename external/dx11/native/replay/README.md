# 在原版 DX11 样例录制上验证 NativeLayer

这个后端读取本地图形调用记录。它不加载 `Dx11LabObserver.dll`，也不查找 `Dx11LabMainSurface`。原程序无须修改、重编或预留插件入口。采集工作分成两个阶段，原程序运行时由图形诊断工具记录命令，NativeLayer 在独立的 D3D11 回放进程里分析资源。**这里得到的是回放进程的 COM 对象。没有在原程序内实时运行 NativeLayer。**

## 复测

在项目根目录执行以下命令。本机的回放器和测试记录保存在 Git 忽略的 `work\replay` 内，复测不需要联网、启动原样例或重编宿主。

```powershell
.\external\dx11\native\replay\RunReplay.ps1
```

[RunReplay.ps1](RunReplay.ps1) 校验本次录制的 SHA256，每次运行写入一个新的 `verify-*` 子目录。只回放自己生成并信任的图形记录。本机的 `Inspect.html` 可以直接打开，切换第 440 和 977 帧，点选像素查看设备深度与二维运动矢量。

## 这次验证的输入

- 硬件为 NVIDIA GeForce RTX 3070 Laptop GPU。使用 [NVIDIA 官方 DLSS SDK v310.9.16](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16) 的 Windows 演示包内原版 `ngx_dlss_demo.exe`，参数为 `-d3d11 -width 960 -height 540`。可执行文件在测试前后的 SHA256 一致，为 `6715046C96B2C7D7A2437EB0D1E85A699F275E0000D7773029A2F7F5BC1DA676`。没有安装 ReShade。
- 使用 [apitrace 15.0.1](https://github.com/apitrace/apitrace/releases/tag/15.0.1) 录制，手动操作的等价步骤为等待场景显示、按 A 向左平移、松开、按 D 向右平移、松开。样例窗口实际接收了定向的按键消息。仅保留本机平移测试记录，约 228 MiB，含场景资产和本机路径信息。
- [Connect.py](Connect.py) 在 apitrace 的本地离线回放器源码副本里连接 NativeLayer。它把回放的 DX11 操作转交给现有的 [NativeHooks](../NativeHooks.cpp)，并将实际回放 `Present` 的接收对象交给 [Replay.cpp](Replay.cpp)。首次正常呈现时，NativeLayer 通过交换链取得设备与即时上下文，并交叉核对对象身份。录制时的对象编号只用于记录，不能在另一进程里当作指针解引用。
- 开启 `NativeOptions.namedGBuffer` 后，识别同一绘制阶段内同时可写的深度资源 `DepthBuffer` 和唯一速度资源 `MotionVectors`。名称来自样例自己的调试标签。格式与位置只用于验证，MRT 槽位由遍历得出。默认不开启这条名称规则。回放禁用相机补算和共享帧发布，避免把重投影或离线数据计为实时引擎 MV。
- 在换绑或清除前复制纹理。在下一次呈现前对副本做 CPU 读回。底层资源为 960×540，几何视口为左上角的 480×270。只统计有效区域。这个读取器支持本次录制的 D24S8 深度和 RG16F 速度，单一主交换链、单线程回放，未覆盖所有 DX11 渲染器。

## 实测结果

第 1 帧仅用于初始化。第 2 至 1364 帧均读到了配对纹理，速度输出为 MRT 槽 3。每帧有效区域有 129600 个有限二维矢量。以水平平均速度绝对值 0.01 渲染像素为阈值验证方向。

| 状态 | 帧号 | 帧数 |
|---|---|---:|
| 静止 | 2–280、600–806、1148–1364 | 703 |
| 镜头左移，均值为负 | 281–599 | 319 |
| 镜头右移，均值为正 | 807–1147 | 341 |

| 帧 | 深度范围 | 平均 MV，渲染像素 |
|---|---|---|
| 440 | 0.918762–0.992818 | (−0.575899, +0.000222) |
| 977 | 0.918756–0.992818 | (+0.397024, −0.000357) |

`frames.csv` 记载每帧的回放事件号、视口、深度范围、非零速度数量、幅度超过 0.01 的像素数、最大幅度的原始矢量和平均矢量。原始文件按小端、从左上到右下紧密排列，没有行填充。每张图的路径分别为 `frame-<帧号>.depth.f32` 和 `frame-<帧号>.mv.rg16f`。前者是去掉模板位、归一化但未线性化的设备深度，后者是原始的两个半精度分量。样例的运动定义为上一帧窗口位置减当前帧位置，并修正了抖动。数值未放大到输出分辨率。

## 从源码构建离线读取器

本机已经构建好了 `work\replay\NativeReplay.exe`。以下为需要重建时的步骤。在 x64 MSVC 开发者命令行中使用 CMake、Ninja、Python 3.10+ 以及带 FXC 和 C++/WinRT 的 Windows SDK。准备一份单独的 apitrace 15.0.1 源码副本及对应版本的 brotli、directxmath、libpng、snappy、zlib、zstd 子模块。连接脚本会修改指定副本的 CMake 文件、进程命名选项和回放代码生成器。只构建离线回放器。

```powershell
.\external\Build.ps1 -Native
$src = '.\work\apitrace-15.0.1'
$build = '.\work\replay-build'
python .\external\dx11\native\replay\Connect.py $src
cmake -S $src -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_CLI=OFF -DENABLE_GUI=OFF -DBUILD_TESTING=OFF
cmake --build $build --target d3dretrace
Copy-Item -LiteralPath "$build\d3dretrace.exe" -Destination .\work\replay\NativeReplay.exe
.\external\dx11\native\replay\RunReplay.ps1
```

[Inspect.py](Inspect.py) 可以用两个选定帧的原始文件和同目录的 CSV 生成本地交互图，并交叉核对逐像素统计。示例为 `python .\external\dx11\native\replay\Inspect.py .\work\replay 440 977`。
