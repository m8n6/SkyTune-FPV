# Credits and licenses / 项目来源与许可

本项目在 Windows 上将 kepyur 的模拟图传与 HDZero 解码器接到 BirriaSDR 的 MT7921AU 接收库。桌面接收程序采用 [GPL v2](LICENSE)。四个 Git 子模块保留各自的许可和版权声明。下文列出具体版本、使用方式和上游贡献。

The Windows application connects kepyur's video decoders to an MT7921AU receiver. The desktop application is distributed under the [GNU GPL v2](LICENSE). Each Git submodule retains its own license and copyright notices. This is an independent integration.

## Video decoding / 视频解码

- [gilankpam/kepyur at 43406cd](https://github.com/gilankpam/kepyur/tree/43406cd0b550ceedfdcd2fff69f796376791c98a/native/dsp) provides the PAL and NTSC analog decoder, spectrum helpers, channel table and HDZero decoder compiled into the application. The offline demos use its `native/tests/decoder_tests.cpp` and `native/tools/hdz_tx.h` to generate synthetic inputs. See the [GPL v2 license](https://github.com/gilankpam/kepyur/blob/43406cd0b550ceedfdcd2fff69f796376791c98a/LICENSE) and [third-party notices](https://github.com/gilankpam/kepyur/blob/43406cd0b550ceedfdcd2fff69f796376791c98a/THIRD_PARTY_NOTICES.md).
- [Kepyur's HDZero notes](https://github.com/gilankpam/kepyur/blob/43406cd0b550ceedfdcd2fff69f796376791c98a/native/dsp/hdz/README.md#L10-L16) trace the decoder in this revision to [Auburn/fpvDROID at 565a8b6](https://github.com/Auburn/fpvDROID/tree/565a8b6/native/dsp), a fork of kepyur. [Kepyur also credits](https://github.com/gilankpam/kepyur/blob/43406cd0b550ceedfdcd2fff69f796376791c98a/README.md#L93-L95) fpvDROID for analog weak-signal work and comb filtering, and [Play RX](https://github.com/scerstt/PlayRX) for picture processing.

## XR1710G host receiver / 主机接收端

The [Linux CLI](xr_rx) and [read-only input](backends/xr1710g/shm.cpp) use GPL-2.0-only and link the same pinned Kepyur DSP described above. The test fixtures are generated locally from the existing SkyTune generator. FFTW is a separate build dependency of the stream publisher. No compiled libraries or recordings are distributed here.

The standalone [stream publisher](xr_rx/host/stream) and the original Python stream tests come from [h0m3us3r/w1700k-sdr at 0b0413e](https://github.com/h0m3us3r/w1700k-sdr/tree/0b0413e4309f0c083702fa4eb2d1c2bca4532163/host/stream), via [zhouzhiwen2000/xr1710g-sdr](https://github.com/zhouzhiwen2000/xr1710g-sdr). They retain their [MIT notice](xr_rx/host/stream/LICENSE) and SPDX identifiers. Changes include startup diagnostics, bounded reordering, loopback defaults, a CMake build and new tests. See each file for its license.

[t0x0/w1700k](https://github.com/t0x0/w1700k/blob/c8ce2b09198fc8348a3d5bab769d22da205212d3/services/fpv/src/fpv_mosaic.c) provides a reference for simultaneous analog Raceband channels. The synthetic four-channel HDZero experiment here uses independent NumPy/SciPy filters and the Kepyur decoder.

## MT7921 PCIe on RK3576 / RK 桌面与 PCIe 采集

The [Qt window](rk_rx) uses Kepyur's pinned native analog DSP. The [offline test generator](rk_rx/tests/bars.cpp) builds on its synthetic color bars. SkyTune adds the local Unix socket client, Q14/I14 conversion, PAL dropout repair, bounded processing queues and Qt controls. The [mt7921e-sdr companion](https://github.com/m8n6/mt7921e-sdr/tree/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42) runs separately. It draws on [BirriaSDR](https://github.com/luigifcruz/BirriaSDR/tree/3b227724d7a8ea9f447248b45ce8c586f818ed5f) for MT7961 capture and tuning, [mt7922-sdr](https://github.com/unstablerobotgf/mt7922-sdr/tree/ae3e8102fdec1ee0094c8238c8a90950da145e81) for PCIe startup and event transport, and Linux mt76. See its [component notices](https://github.com/m8n6/mt7921e-sdr/blob/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42/NOTICE.md).

RK 窗口沿用固定版本的 Kepyur 模拟解码器和合成彩条。SkyTune 提供本机套接字客户端、采样格式转换、PAL 短时坏点修复、有界处理队列及 Qt 界面。独立采集端参考了 BirriaSDR 的 MT7961 采样和调谐、mt7922-sdr 的 ROM 启动顺序及 PCIe 事件传输，并在 Linux mt76 上适配。MT7922 是参考项目的芯片，本项目实际测试的是 `14c3:7961`。窗口不附带固件或内核模块。

## MT7921AU and USB / 网卡与 USB 采集

- [Tangy-Soup/BirriaSDR-windows at c138fb8](https://github.com/Tangy-Soup/BirriaSDR-windows/tree/c138fb82c30f2a9126635fa80e015c152da7ab88) supplies the native Windows capture library and RAM-resident device program. Its [NOTICE](https://github.com/Tangy-Soup/BirriaSDR-windows/blob/c138fb82c30f2a9126635fa80e015c152da7ab88/NOTICE) credits the [ot0tot Windows port](https://github.com/ot0tot/BirriaSDR/tree/35439a9) and documents the [BSD-3-Clause-Clear notices](https://github.com/Tangy-Soup/BirriaSDR-windows/blob/c138fb82c30f2a9126635fa80e015c152da7ab88/LICENSES/BSD-3-Clause-Clear.txt) for the mt76-derived USB transport and boot code.
- [luigifcruz/BirriaSDR at 3b22772](https://github.com/luigifcruz/BirriaSDR/tree/3b227724d7a8ea9f447248b45ce8c586f818ed5f) is the upstream project. Our [build script](win_backend/build.py) adapts its [checksum routine](https://github.com/luigifcruz/BirriaSDR/blob/3b227724d7a8ea9f447248b45ce8c586f818ed5f/tools/rebuild_firmware.py) and backports the [DMA framing fix](https://github.com/luigifcruz/BirriaSDR/pull/20) and corresponding [frame parser](https://github.com/luigifcruz/BirriaSDR/blob/3b227724d7a8ea9f447248b45ce8c586f818ed5f/src/chips/mt7921_frame.c) into a local build copy of the Windows fork. The MIT notice is reproduced below.
- [libusb at 87a5563](https://github.com/libusb/libusb/tree/87a55632db62c9bdc58cd31d3ccfa673f1bb017f) supplies the separate `libusb-1.0.dll` under [LGPL-2.1-or-later](https://github.com/libusb/libusb/blob/87a55632db62c9bdc58cd31d3ccfa673f1bb017f/COPYING).
- [MtkWifiRev/Mtk79ICAP](https://github.com/MtkWifiRev/Mtk79ICAP) is a research reference. The [Windows fork's acknowledgments](https://github.com/Tangy-Soup/BirriaSDR-windows/blob/c138fb82c30f2a9126635fa80e015c152da7ab88/README.md#L733-L743) describe its contribution to understanding MT7921 capture settings. The application uses BirriaSDR at runtime.

## BirriaSDR MIT notice

```text
MIT License

Copyright (c) 2026 Luigi C.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
