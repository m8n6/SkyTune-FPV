# SkyTune RK

[English](README.md) · [返回 SkyTune FPV](../README.zh-CN.md) · [来源与许可](../NOTICE.md)

Linux arm64 上的中文 Qt 5 模拟图传窗口。采集由单独安装的 [mt7921e-sdr](https://github.com/m8n6/mt7921e-sdr/tree/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42) 负责，窗口只接收本地数据、解码并显示。

## 先离线编译测试

需要 CMake 3.18 或更新版本、C++20 编译器、Qt 5.15 Widgets 开发包、libatomic 和 Python 3.10 或更新版本。Linux 构建只需 Kepyur 子模块。在 SkyTune 仓库根目录用普通用户执行。

```sh
git submodule update --init kepyur
cmake -S rk_rx -B build/rk -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build/rk -j4
ctest --test-dir build/rk --output-on-failure
```

测试覆盖 14 位有符号分量、计数回绕、两轮离线 PAL 窗口、坏槽位和文件截断。彩条临时生成，结束后自动释放，无需网卡、提权或录像。也可运行 `build/rk/skytune-rk --replay path.qi14 5 1` 回放自己的 32 MiB 原始 Q14/I14 文件，末两项为秒数和次数。Windows 版的 CS16 录制文件使用另一种排列。

## 打开窗口

执行 `build/rk/skytune-rk`。需要桌面菜单入口时，可执行 `cmake --install build/rk`，按上面的配置安装到当前用户的 `~/.local/bin` 和 `~/.local/share/applications`。单纯打开窗口不会更换驱动。实收会检查参考板的 `card0-HDMI-A-1` 输出。

实收前先按[采集仓库的中文说明](https://github.com/m8n6/mt7921e-sdr/blob/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42/README.zh-CN.md) 在匹配的 DShanPi A1 上配对、检查并安装助手。保持本机桌面已解锁和千兆有线连接，拔下外接 USB 无线网卡。断开板载 Wi-Fi 的网络连接，保留无线电开启。接收期间会临时切换两个模块，异常时可能需要重启。只接收自己的或获准接收的信号。

| 操作 | 方法 |
| --- | --- |
| 开始 | 点 **开始接收** 或按空格，在系统弹窗中授权本机助手 |
| 全屏 | 按 F11 或双击画面 |
| 停止 | 点 **停止接收** 或按空格，Esc 会先退出全屏 |
| 关闭窗口 | 自动请求停止，读完剩余数据并等待驱动恢复 |

普通窗口持续运行到手动停止或异常退出。短测可运行 `build/rk/skytune-rk --pilot 10`，再点击开始。绿色 LIVE 表示视频已锁定。停止后等到出现 **原驱动已恢复** 再退出。若未确认恢复，请保留网线并按采集端说明检查。最近一次状态摘要在 `$XDG_RUNTIME_DIR/skytune-rk-last.json`，窗口不录制 IQ 和视频。

## 硬件与性能边界

样卡是 M.2 外形，贴纸写着 **MT7921A-K**，Linux 识别为 PCIe `14c3:7961`、驱动 `mt7921e`。没有核实贴纸来源或是否翻新。当前只测过 5865 MHz 的 PAL 模拟图传，本振 5860 MHz，软件处理 +5 MHz 偏移，输入 40 MS/s。没有集成搜台和 HDZero。

[两次实收](https://github.com/m8n6/mt7921e-sdr/blob/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42/docs/RESULTS.md) 的窗口平均每秒取图约 50 次。窗口优先显示最新锁定场，显示较慢时会跳过旧场。按 286.93 秒采样时间与服务累计 CPU 时间估算，窗口加接收服务平均约占 3.1 个逻辑核，内核另有 64 MiB 环形缓冲。整机还会有中断、桌面合成等开销。上述实收用的是实验版，公开版窗口已在 RK 上离线通过测试，与重新封装的服务一起实收仍待验证。
