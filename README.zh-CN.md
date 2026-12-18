# SkyTune FPV

简体中文 · [English](README.md) · [项目来源与许可](NOTICE.md) · [新增接收设备](backends/xr1710g/README.md)

SkyTune FPV 提供两套中文桌面接收程序。**Windows x64 版**通过 MT7921AU USB 3 网卡接收模拟图传、解码 HDZero。**[SkyTune RK](rk_rx/README.zh-CN.md)** 在 Linux 桌面上通过 MT7921 PCIe 网卡显示模拟图传。两端均使用 [Kepyur](https://github.com/gilankpam/kepyur) 的视频解码器。

| 平台 | 网卡 | 使用入口 |
| --- | --- | --- |
| Windows x64 | MT7921AU USB 3 | [编译 Windows 版](#在-windows-上编译) |
| RK3576，Linux arm64 | M.2 PCIe `14c3:7961`，贴纸写着 MT7921A-K | [编译和测试 RK 窗口](rk_rx/README.zh-CN.md) |
| Linux x86-64 命令行 | XR1710G SDR1，UDP 输入与本机共享内存 | [编译及回放](xr_rx/README.md) · 仅合成验证 |

## SkyTune RK 的 PCIe 实测

拔掉 USB 网卡后，在一台 RK3576 上连续显示过 5865 MHz 的实时 PAL 彩色画面，两次手动停止前分别接收 202.84 秒和 84.09 秒，窗口平均每秒取出 49.75 和 49.80 场。[实测记录](https://github.com/m8n6/mt7921e-sdr/blob/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42/docs/RESULTS.md) 列出了采样数和窗口跳过的场数。仅记录贴纸与系统识别信息，未验证卡的来源或是否翻新。

RK 窗口对接独立的 [mt7921e-sdr 采集端](https://github.com/m8n6/mt7921e-sdr/tree/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42)。上述实收使用实验版，重新整理的公开版本已在 RK 上编译并完成离线测试。RK 版目前固定在这个模拟频道，下面的 HDZero、自动搜台和增益控制属于 Windows 版。

## Windows 版功能

| 模式或设备 | 已实现 | 验证情况 |
| --- | --- | --- |
| MT7921AU | 单路 40 MS/s 采集、在线调谐、增益和接收链选择 | 实测 USB `0E8D:7961`，使用 libusbK |
| 模拟图传 | 自动搜台、PAL / NTSC 识别、行同步和色锁显示 | 实机收到 PAL 彩色画面，PAL 和 NTSC 通过合成测试 |
| HDZero | 自动搜台、手动选台、宽窄带识别和 IQ 镜像检查 | 实收 Freestyle 搭配 Micro V3 的 R5 频道 720p60 画面。720p60、540p60 和 1080p30 合成搜台通过 |
| 本地文件 | 回放交错 CS16 IQ、生成测试图 | 无需网卡 |
| XR1710G | 独立的 Linux 接收程序 | [离线测试说明](xr_rx/README.md)。Windows 界面未接入 |

## 项目来自哪里

| 环节 | 上游贡献 |
| --- | --- |
| 模拟视频 | [gilankpam/kepyur](https://github.com/gilankpam/kepyur) 提供 FM 解调、PAL / NTSC 解码、频谱分析和频道表。上游还注明 [fpvDROID](https://github.com/Auburn/fpvDROID) 贡献了弱信号处理与梳状滤波改进。 |
| HDZero | 使用 [kepyur 的 HDZero 解码目录](https://github.com/gilankpam/kepyur/tree/43406cd0b550ceedfdcd2fff69f796376791c98a/native/dsp/hdz)。本项目固定的版本从 [Auburn/fpvDROID](https://github.com/Auburn/fpvDROID/tree/565a8b6/native/dsp/hdz) 的 `565a8b6` 同步了该实现，其前身为 kepyur-hd。图像处理还要感谢 [Play RX](https://github.com/scerstt/PlayRX)。 |
| MT7921AU 原始 IQ | 上游是 [luigifcruz/BirriaSDR](https://github.com/luigifcruz/BirriaSDR)。Windows 版本基于 [Tangy-Soup/BirriaSDR-windows](https://github.com/Tangy-Soup/BirriaSDR-windows) 和 [libusb](https://github.com/libusb/libusb)，其中 Windows 平台适配还使用了 [ot0tot](https://github.com/ot0tot/BirriaSDR) 的工作。构建时在临时副本中移植主线 [PR #20 的 DMA 分帧修复](https://github.com/luigifcruz/BirriaSDR/pull/20)。 |
| 研究参考 | [MtkWifiRev/Mtk79ICAP](https://github.com/MtkWifiRev/Mtk79ICAP) 展示了另一种 MT79 采集方案。当前 Windows 程序走 BirriaSDR，无需安装 Mtk79ICAP。 |

**SkyTune 做的工作**包括 Windows 原生界面、[统一 IQ 输入接口](backends/iq_source.h)、[MT7921 接入](backends/mt7921/source.cpp)、[接收与搜台流程](win_rx/receiver.cpp)、[模拟视频候选评分](win_rx/analog_scan.cpp)以及离线回归测试。具体提交版本、版权及许可见 [NOTICE.md](NOTICE.md)。

## 在 Windows 上编译

准备 Git、64 位 Python 3.10 或更新版本、Visual Studio 2022 的 C++ x64 工具及 Windows SDK、包含 `clang-cl` 的 LLVM、CMake 3.22 或更新版本和 Ninja。前端已用 clang-cl 19 编译通过。工具未加入 PATH 时，可将 `LLVM_BIN`、`NINJA_BIN` 指向对应目录，将 `VC_VARS64` 指向 `vcvars64.bat`。

```powershell
git clone https://github.com/m8n6/SkyTune-FPV.git
Set-Location SkyTune-FPV
git submodule update --init --depth 1
.\win_backend\build.cmd
.\win_rx\build.cmd
.\build\win\SkyTune-FPV.exe
```

GitHub 的源码 ZIP 不含子模块内容，请用 Git 检出固定版本。第一条构建脚本会生成并离线验证两个 DLL。运行时请将 `SkyTune-FPV.exe`、`birriasdr.dll` 和 `libusb-1.0.dll` 放在同一个可写目录。`build/win/mock` 中的 DLL 仅供测试。

## Windows 版第一次接收

1. **先试播。** 点「离线试播」，可选 PAL、NTSC 或两种 HDZero 合成画面。单独打开程序不会启动网卡采集。
2. **确认 USB 接口。** 实测网卡以 USB 3 SuperSpeed 连接，唯一接口使用 libusbK 3.1.0.0。不同网卡的接口号可能不同。更换 Wi-Fi 接口驱动会影响该接口的正常联网功能。采集时会向网卡 RAM 加载临时程序。请勿修改其他网卡的驱动。
3. **自动搜台。** 选择「模拟图传」，点「自动搜台」或按 **S**。程序先比较去直流功率和频谱，再对候选频点检查行场同步，并在选中的接收中心复核视频。色锁会提高评分，黑白视频也能通过。只有强载波而缺少视频同步时不会出图。
4. **HDZero 搜台。** 选择「HDZero」，点「自动搜台」或按 **S**。从当前频率开始，依次检查 [R1–R8、E1、F1、F2、F4 和 L1–L8](https://docs.hd-zero.com/vtx-general)，相同频点只检查一次。程序根据 OFDM 循环前缀判断宽窄带，解码器锁定并解出至少两帧后才转入实时播放。选择第一个通过验证的频道，搜不到时自动释放网卡。
5. **手动选台。** 两种模式都可以选择频道再点「手动接收」。空格启停，Esc 可停止搜台或接收。模拟模式默认 A1、5865 MHz、链 0、增益 5/7。出现过载提示时可试 4/4，信号弱时可试 5/14，停止后可以切换接收链。

**HDZero 近距离实测。** 一张 MT7921AU 接收 Freestyle 搭配 Micro V3 的画面。Windows 窗口从 R5（5806 MHz）开始搜台，验证并锁定 720p60。使用接收链 0、增益 4/4，一次 51.0 秒的 USB 采集（含搜台）共解出 3,039 帧，稳定后约 60 帧/秒。当次未报告丢帧、断流、队列溢出或 USB 传输错误。以上数据不能衡量显示延迟。5/14 档接收过载明显。Windows 的 HDZero 窗口默认使用 4/4。不同接收中心重复测到同一窄带峰值时，仅提示未确认的频道。用 `SkyTune-FPV.exe --hdz R5` 可预选该频道，启动时不会占用网卡。

**一次短测结果。** Windows 原型从 5740 MHz 开始扫描，遍历 66 个接收中心后选中 5866 MHz，锁定 PAL 彩色。观测时行同步为 97.75%，每秒约 49.5 次画面更新，未报告源断流或队列丢块。手动调到 5865 MHz 也能锁色。宽带信号可以覆盖多个相邻频道，仅凭搜到的接收中心无法确定发射端的频道开关位置。以上数据来自拆分设备接口前的原型。

## 离线验证与扩展

```powershell
ctest --test-dir build/win --output-on-failure
.\tests\offline.ps1
```

离线脚本在本机生成样本，检查视频解码、模拟设备断流恢复、自动选台、取消及纯噪声场景。每次运行约需 450 MB 磁盘空间。手动录制一秒 IQ 约占 160 MB，格式为 40 MS/s、小端有符号 16 位 I、Q 交错。IQ、视频、日志和测试生成物均排除在 Git 之外。

[XR1710G 接收后端](backends/xr1710g/README.md)在 Linux 读取定频 40 MS/s 数据流，命令行和合成测试可独立编译。

## 许可

桌面程序采用 [GNU GPL v2](LICENSE)。子模块保留各自的许可与版权声明。本项目为独立开发，与上游项目和硬件厂商没有官方隶属关系。请仅接收获授权的信号。
