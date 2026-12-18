# SkyTune XR · Linux SDR receiver

The CLI consumes a single 40 MS/s SDR1 stream through a local shared memory publisher. It decodes HDZero or analog PAL/NTSC and can output raw RGBX. All XR results below are synthetic. The four-channel check uses sequential offline replay. Live XR1710G video, RF bandwidth and sustained throughput remain unverified.

**本目录只包含主机接收端。** 现有 Windows 和 RK 桌面程序可独立使用。XR 版本没有调谐、扫频、增益控制或设备管理功能。输入端需自行提供已调好的单路 SDR1。

## Linux build and tests / 构建与测试

在仓库根目录使用 Linux x86-64、CMake 3.22+、C++20、单精度 FFTW3 开发库、Python 3.10+、NumPy 和 SciPy。只需检出 Kepyur 子模块。准备约 400 MiB 可用临时空间和至少 65 MiB 空闲的 /dev/shm。

```sh
git submodule update --init kepyur
cmake -S xr_rx -B build/xr -DCMAKE_BUILD_TYPE=Release
cmake --build build/xr -j4
ctest --test-dir build/xr --output-on-failure
samples=$(mktemp -d)
build/xr/xr-fixtures "$samples" --all
python3 xr_rx/tests/replay.py build/xr/w1700k-stream build/xr/skytune-xr "$samples"
python3 xr_rx/tests/quad_ddc.py "$samples" build/xr/hdz_replay
```

生成器只在本地写入五份合成样本，拒绝覆盖同名文件。脚本使用回环地址，不依赖真实设备。四路脚本另建临时目录并在退出时清理。生成的五份样本留在 `$samples`，可重复用于测试。

## Receiving / 接收

```text
SDR1 UDP → w1700k-stream → v1 shared ring → SkyTune IqSource → Kepyur → RGBX
```

下面两个命令分别在同一 Linux 主机的两个终端运行。示例监听回环地址，端口 7700。使用独立采集端时，将监听地址换成本机直连接口的 IPv4，先等发布端打印 serving。每个地址和端口只运行一个发布者。多个消费者共享同一个环。

```sh
build/xr/w1700k-stream --bind 127.0.0.1 --name /sky-xr --rx-threads 2 --workers 2 --ring-mib 128 --report 1
build/xr/skytune-xr --name /sky-xr --center-hz 5806000000
```

- `--center-hz` 声明输入中心频率，`--offset-hz` 是信号频率减去输入中心频率，默认 0。默认 HDZero，自动识别宽窄带。另加 `--analog` 解模拟视频。
- 默认在 Ctrl+C 停止时打印 JSON。可传 `--pairs N` 在收到 N 个复采样后停止。输入不足且发布者仍存活时会等待新样本，可用 Ctrl+C 取消。退出码 0 表示结束时有画面且锁定，1 表示运行或参数错误，2 表示未满足采样数或缺少参数，3 表示无锁。
- `--frames` 将 RGBX 写到标准输出，JSON 写到标准错误。逐帧输出原生大小，尺寸变化会报错，避免混合两种布局。暂停读取会阻塞输出，读环落后将计入错误和缺口。已知 720p60 输入的播放示例见下方。

```sh
build/xr/skytune-xr --name /sky-xr --center-hz 5806000000 --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 960x720 -framerate 60 -i -
```

## Transport / 接收边界

- 小端 SDR1，每包 16 字节头，支持完整 8192 字节 raw 或 7168 字节 packed，短事件不占样本时间。raw 路径需容纳 8236 字节 IPv4 数据报。旧格式的应用层分片单独计入 pieces，不拼接。仅使用固定单链 40 MS/s 输入，v1 没有提供全部射频元数据，详见[适配器说明](../backends/xr1710g/README.md)。
- 启动、空闲超过一秒或重启后，在前 128 个有效完成项或约 32 ms 中先到的界限确定基准。相对首个序号最多回看 127 项。小于已发布基准的包仍归入 before_start 或 late。startup_pending 是待提交项数，startup_rewind 是首个处理序号与最终基准的差值。未抵达接收端的首包无法靠重排恢复。
- 重新启动发布端时，如共享内存名称已占用，请先核对原进程或选新名称。发布端不会删除创建前已存在的对象。
- 对完整 raw 单轮流，停止送样、等待报告稳定后核对发送量、datagrams、slices、newest 和已知首序号。无事件时四个数量应相等，startup_pending、before_start、pieces、lost、late、overruns、duplicates、bad 和 socket_drops 应全部为 0。末尾缺包且后续不足 1024 项时，发布位置可能停在缺口，单独检查 lost 会漏报。

## Validation / 合成验证

每个样本含 12,582,912 对 IQ。回放程序先把前两片倒序，分批发入回环 UDP，再逐个核对 6,144 个槽位的标签和全部 CS16 数据，最后读环解码。节流回放不测实时吞吐。

| 输入 | 视频输出 | 备注 |
| --- | ---: | --- |
| HDZero 720p60 | 18 帧 | 960 × 720 |
| HDZero 540p60 | 18 帧 | 720 × 536 |
| HDZero 1080p30 | 8 帧 | 模式识别阶段报告丢 1 帧，IQ 完整 |
| PAL / NTSC | 12 / 14 帧 | 720 × 576 / 720 × 484 |

四路实验将两个合成源错开时间和载波，组合为 R5–R8 的 160 MS/s 信号，中心 5861.5 MHz，模拟 14 位量化。四个数字下变频器各输出 40 MS/s，依次回放 160 ms，各解出 8 帧。去掉 R6 后其余三路保留，R6 无锁且输出 0 帧。此实验不经过设备、UDP 和共享环，尚无四路并发显示或吞吐结论。

[来源与许可](../NOTICE.md) · [MIT stream publisher](host/stream/LICENSE) · [GPL v2](../LICENSE)
