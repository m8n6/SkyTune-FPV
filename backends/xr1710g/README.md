# XR1710G shared memory input

[Build and replay / 构建与回放](../../xr_rx/README.md) · [IqSource](../iq_source.h) · [License](../../NOTICE.md)

The Linux CLI links [shm.cpp](shm.cpp). The Windows target links [source.cpp](source.cpp) and explicitly rejects this input. Neither target substitutes a USB adapter. Keep exactly one publisher per UDP endpoint and choose a unique POSIX shared memory name. The Linux reader opens it read-only.

## 接口

- `make_xr1710g("/my-stream")` 读取指定的 v1 共享环，无参时使用 `/w1700k-stream`。先启动发布者，再调用 `open` 和 `run`。回调串行执行，样本只在回调期间有效。
- `open({5'806'000'000ULL, sky::sample_rate, 0})` 声明固定 5806 MHz、40 MS/s、单链。中心频率、链数由输入端保证。共享头中的采样率为 0 表示未知，其他非 40 MS/s 值会被拒绝。增益和抑制由输入端管理，`tune` 不可用。
- 从当前流仍保留的最早一片读起。每片 2048 对 I、Q，CS16，标称满幅 8192。首个有效块的 `first` 为 0。EVENT 不耗样本时间，采样开始后每个 LOST 占 2048 对。已校正的 FLAT 样本原样传递。
- 换轮、丢片、读取落后或复制前后标签变化会通知 `gap`。连续中断只通知一次，未知长度的缺口不推算采样时长。解码器须清空原同步状态。
- `cancel()` 可重复调用，等 `run` 返回再 `close()`。发布者心跳停更达到一秒会报错，需要重新打开。发布者存活但输入停止时，读取线程会等到恢复或取消。

`StreamStats` 中的 bytes、packets、filtered_packets 分别取发布者自启动以来的 bytes、datagrams、before_start。errors 汇总 bad、pieces、late、duplicates、socket_drops、lost 和本读端的错槽与覆盖计数。一次缺口可能影响多个计数。发布者约每 100 ms 更新一次统计，最终核对要等送样停止后计数稳定。
