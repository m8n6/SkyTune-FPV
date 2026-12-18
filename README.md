# SkyTune FPV

**[简体中文](README.zh-CN.md)** · English · [Credits and licenses](NOTICE.md) · [Adding a receiver](backends/xr1710g/README.md)

SkyTune FPV receives video on two platforms. **Windows x64** uses an MT7921AU USB 3 adapter for analog video and HDZero decoding. **[SkyTune RK](rk_rx/README.md)** is a Linux Qt window for analog video over MT7921 PCIe. Both use the [Kepyur](https://github.com/gilankpam/kepyur) decoder and have Chinese controls.

| Platform | Receiver | Start here |
| --- | --- | --- |
| Windows x64 | MT7921AU USB 3 | [Build the Windows app](#build-on-windows) |
| Linux arm64 on RK3576 | M.2 PCIe `14c3:7961`, sticker reads MT7921A-K | [Build and test the RK window](rk_rx/README.md) |
| Linux x86-64 CLI | XR1710G SDR1 via UDP and local shared memory | [Build and replay](xr_rx/README.md) · synthetic validation only |

## SkyTune RK on PCIe

With the USB adapter unplugged, one RK3576 setup showed live PAL color at 5865 MHz in two sessions lasting 202.84 and 84.09 seconds. The window took about 49.75 and 49.80 fields per second. The [bench report](https://github.com/m8n6/mt7921e-sdr/blob/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42/docs/RESULTS.md) explains sample counts and skipped display fields. The label is unverified beyond the observed sticker.

The RK window uses the separate [mt7921e-sdr receiver](https://github.com/m8n6/mt7921e-sdr/tree/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42). The new public packaging was built and tested offline. The hardware measurements used the lab build. The RK target is fixed to analog video on this channel. HDZero, scanning and the gain controls below are Windows features.

## Windows receiver

| Input or mode | What works | Validation |
| --- | --- | --- |
| MT7921AU | One receive chain at 40 MS/s, live tuning, gain controls | Tested on USB `0E8D:7961` with libusbK |
| Analog | Channel scan, manual tuning, sync and color indicators | Live PAL color video and generated PAL / NTSC tests |
| HDZero | Auto scan and manual tuning, wide / narrow detection and IQ polarity check | Live 720p60 video from a Freestyle with Micro V3 on R5. Synthetic 720p60, 540p60 and 1080p30 scans passed |
| Local files | Replay interleaved CS16 IQ, generate test patterns | Works without a radio |
| XR1710G | Separate Linux receiver | [Offline validation](xr_rx/README.md). The Windows GUI does not offer this input. |

## Where the code comes from

| Layer | Upstream and contribution |
| --- | --- |
| Analog video | [gilankpam/kepyur](https://github.com/gilankpam/kepyur) provides FM demodulation, PAL / NTSC decoding, spectrum helpers and channel tables. Its upstream notes credit [fpvDROID](https://github.com/Auburn/fpvDROID) for weak-signal and comb-filter improvements. |
| HDZero | We build [kepyur's HDZero DSP](https://github.com/gilankpam/kepyur/tree/43406cd0b550ceedfdcd2fff69f796376791c98a/native/dsp/hdz). That revision imports [Auburn/fpvDROID](https://github.com/Auburn/fpvDROID/tree/565a8b6/native/dsp/hdz) at `565a8b6`, descended from kepyur-hd. Kepyur also credits [Play RX](https://github.com/scerstt/PlayRX) for picture processing. |
| MT7921AU capture | [luigifcruz/BirriaSDR](https://github.com/luigifcruz/BirriaSDR) is the upstream SDR project. We build [Tangy-Soup/BirriaSDR-windows](https://github.com/Tangy-Soup/BirriaSDR-windows), which credits [ot0tot](https://github.com/ot0tot/BirriaSDR), with [libusb](https://github.com/libusb/libusb). Our build backports the [DMA framing fix in PR #20](https://github.com/luigifcruz/BirriaSDR/pull/20) into a staging copy. |
| Research reference | [MtkWifiRev/Mtk79ICAP](https://github.com/MtkWifiRev/Mtk79ICAP) documents a separate MT79 capture approach. SkyTune runs through BirriaSDR and does not require Mtk79ICAP. |

**SkyTune's contribution** is the native Windows UI, a common [IQ source interface](backends/iq_source.h), the [MT7921 adapter](backends/mt7921/source.cpp), [receiver and scan control](win_rx/receiver.cpp), [analog signal ranking](win_rx/analog_scan.cpp) and offline regression tests. See [NOTICE.md](NOTICE.md) for exact revisions and attribution.

## Build on Windows

Install Git, Python 3.10+ x64, Visual Studio 2022 with the C++ x64 tools and Windows SDK, LLVM with `clang-cl`, CMake 3.22+ and Ninja. The tested frontend compiler was clang-cl 19. If necessary, set `LLVM_BIN` and `NINJA_BIN` to their binary directories and `VC_VARS64` to the path of `vcvars64.bat`.

```powershell
git clone https://github.com/m8n6/SkyTune-FPV.git
Set-Location SkyTune-FPV
git submodule update --init --depth 1
.\win_backend\build.cmd
.\win_rx\build.cmd
.\build\win\SkyTune-FPV.exe
```

Use Git to obtain the pinned dependencies. GitHub's source ZIP omits submodule contents. The first script builds and tests both DLLs offline. Keep `SkyTune-FPV.exe`, `birriasdr.dll` and `libusb-1.0.dll` together in a writable folder. The DLL under `build/win/mock` is only for tests.

## Receive video on Windows

1. **Try it offline.** Choose **离线试播** for generated PAL, NTSC or HDZero patterns. Opening the app does not start capture.
2. **Check the USB interface.** The tested adapter used USB 3 SuperSpeed and libusbK 3.1.0.0 on its only interface. Interface numbers vary. Rebinding a Wi-Fi interface takes it out of normal network service. Capture loads a temporary program into device RAM. Do not change the driver of an unrelated adapter.
3. **Find analog video.** Choose **模拟图传**, then **自动搜台** or press **S**. The scan estimates power after removing DC, ranks candidate frequencies, checks horizontal and field sync, then confirms the selected center before playback. Color lock improves the score. Monochrome video is accepted. A strong carrier alone cannot pass.
4. **Find HDZero video.** Select **HDZero** and click **自动搜台** or press **S**. The receiver starts at the selected center, then checks [R1–R8, E1, F1, F2, F4 and L1–L8](https://docs.hd-zero.com/vtx-general) without repeating a center. It looks for the OFDM cyclic prefix and requires decoder lock and at least two video frames before switching to live playback. The first verified channel wins. A failed scan releases the adapter.
5. **Tune manually.** Choose a channel and click **手动接收** in either mode. Space starts or stops reception. Esc stops an active scan or stream. The analog default is A1, 5865 MHz, chain 0 and gain 5/7. Try 4/4 if the input clips, or 5/14 for a weak signal. Select another chain while stopped.

**HDZero on the bench.** On one MT7921AU with a nearby Freestyle and Micro V3, the Windows scanner started at R5 (5806 MHz) and verified 720p60. Chain 0 at 4/4 delivered 3,039 decoded frames during 51.0 seconds of USB streaming, including acquisition. The steady decode rate was about 60 fps. The receiver reported no frame drops, stream gaps, queue overruns or USB transport errors. These counters do not measure display latency. At 5/14 the input clipped heavily. The Windows HDZero window starts at 4/4. An isolated narrow peak measured at two tuner settings is shown as an unconfirmed hint only. Launching `SkyTune-FPV.exe --hdz R5` preselects the channel without opening the radio.

**Bench result.** A short PAL test starting at 5740 MHz surveyed 66 centers and selected 5866 MHz. The observation showed 97.75% horizontal sync and about 49.5 displayed field updates per second, with no reported source or queue gaps. Manual reception at 5865 MHz also locked color. Adjacent centers can receive the same wideband signal. The selected center does not uniquely identify the transmitter's channel. These observations are from the Windows prototype before the source-interface refactor.

## Test and extend

```powershell
ctest --test-dir build/win --output-on-failure
.\tests\offline.ps1
```

The offline suite generates local test data, verifies both video paths and exercises the mock receiver with a discontinuity, automatic tuning, cancellation and noise. It needs roughly 450 MB of temporary disk space per run. A manual one-second IQ recording is 160 MB at 40 MS/s, little-endian signed 16-bit I then Q. Captures, video, logs and generated test data stay out of Git.

The [XR1710G adapter](backends/xr1710g/README.md) reads a fixed 40 MS/s stream on Linux. Its CLI and synthetic tests build independently of the Windows and RK applications.

## License

The desktop application is distributed under [GNU GPL v2](LICENSE). Submodules retain their own licenses and notices. This independent project is unaffiliated with the upstream projects and hardware vendors. Use it only for signals you are authorized to receive.
