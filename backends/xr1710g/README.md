# XR1710G · planned / 计划支持

[English](#integration) · [中文](#接入约定)

## Integration

The factory reserves `sky::Device::XR1710G`. Selecting it raises an explicit unsupported-device error. The GUI exposes only working inputs. This directory contains no device firmware, host addresses, board settings or network client.

Implement [IqSource](../iq_source.h) in [source.cpp](source.cpp). Keep transport details here. [MT7921](../mt7921/source.cpp) is a reference for lifecycle and error handling.

1. In `open`, validate the sample rate and center frequency, prepare buffers and report real tuning capabilities. Keep board-specific parameters separate from the MT7921 gain presets. Reject unsupported settings explicitly.
2. In `run`, install the sink and prepare the receiver before asking a producer for its first packet. Account for any startup filtering separately. Convert the native stream to **40 MS/s, interleaved signed 16-bit I/Q**, 8192 counts per unit. Resample before delivery if needed or reject the rate.
3. Feed variable-size blocks in order. The first sample pair is index zero. The receiver copies each borrowed block before the callback returns. Signal lost continuity using a sample-index jump or `gap()`. Keep packet, filtered-packet and transport error counts distinct from DSP queue overflow.
4. Support `tune` during streaming only when the hardware allows it. Return the necessary settling interval in sample pairs. For fixed-frequency operation set `live_tuning=false`. Make `cancel` interrupt a blocked read and tolerate repeated requests. Join the producer before `close`.
5. Replace the unsupported-device assertion in [source_test.cpp](../../tests/source_test.cpp) when the backend is implemented. Test startup, gaps, tuning and shutdown using generated data before testing a real board.

## 接入约定

工厂已为 `sky::Device::XR1710G` 留出入口。当前请求该设备会明确报错，不会连接网络或改用 USB 网卡。界面只显示已有实现的输入。

实现 [IqSource](../iq_source.h) 时，设备参数、网络协议和重采样留在本目录。先准备接收缓冲和回调，再通知设备送流。统一输出每秒 4000 万对交错有符号 16 位 I/Q，单位幅度对应 8192。无法满足格式时应明确报错。以复采样对为单位递增序号，断流通过序号跳变或 `gap()` 通知。单独统计启动丢弃、传输错误和解码队列溢出。

支持运行中调谐时报告稳定所需的采样对数。仅支持定频时关闭 `live_tuning`。停止操作须可重复并能唤醒阻塞读。等待接收线程退出后再释放设备。硬件接入前，先用合成分包数据验证启动顺序、丢包、调谐和停止流程。
