# SkyTune RK

[简体中文](README.zh-CN.md) · [SkyTune FPV](../README.md) · [Credits](../NOTICE.md)

A Qt 5 desktop window for one analog FPV channel on Linux arm64. The
window handles video, timing and controls. The separately installed
[mt7921e-sdr service](https://github.com/m8n6/mt7921e-sdr/tree/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42) handles the card. The interface is in Chinese.

## Build and test offline

Run the following from the SkyTune repository root as an ordinary user.
Install CMake 3.18+, a C++20 compiler, Qt 5.15 Widgets development files,
libatomic and Python 3.10+. The pinned Kepyur submodule is the only
submodule required for the Linux build.

```sh
git submodule update --init kepyur
cmake -S rk_rx -B build/rk -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build/rk -j4
ctest --test-dir build/rk --output-on-failure
```

The tests check signed IQ conversion, counter wrap, two offscreen PAL
sessions and two broken inputs. Color bars are generated locally and
removed after testing. No radio, admin privileges or video files are needed.
For optional replay of your own exactly 32 MiB Q14/I14 file, run
`build/rk/skytune-rk --replay path.qi14 5 1`. The final arguments mean
five seconds and one session. Windows CS16 recordings use a different layout.

## Open the window

Run `build/rk/skytune-rk` or optionally install the user menu entry with
`cmake --install build/rk`. The configured prefix places the program in
`~/.local/bin` and the menu file in `~/.local/share/applications`. Opening
the app does not change a driver. The window checks the reference board's
`card0-HDMI-A-1` output for live use.

Before live reception follow the [companion setup and preflight](https://github.com/m8n6/mt7921e-sdr/tree/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42).
It is restricted to one DShanPi A1 profile. Stay at the unlocked local
desktop with wired recovery available, leave the radio enabled but Wi-Fi
disconnected, and remove external USB Wi-Fi adapters. A live session
temporarily replaces two Wi-Fi modules and can require a reboot. Use
only a signal you have permission to receive.

| Action | Control |
| --- | --- |
| Start | Press **开始接收** or Space and authorize the installed helper |
| Full screen | Press F11 or double-click the picture |
| Stop | Press **停止接收** or Space. Esc leaves full screen first |
| Close | The window requests a stop, drains the stream and waits for recovery |

The normal window runs until stopped or a fault occurs. For a bounded
trial use `build/rk/skytune-rk --pilot 10` and click start. A green LIVE
indicator means video sync. Wait for **原驱动已恢复** after stopping.
If recovery is unconfirmed, keep the wired link and use the companion
recovery checks. The last session summary lives in
`$XDG_RUNTIME_DIR/skytune-rk-last.json`. The window records no IQ or video.

## What to expect

The lab card's sticker read **MT7921A-K**. Linux reported an M.2 PCIe
connection, `mt7921e` and `14c3:7961`. The label does not establish origin
or whether the card was refurbished. The lab signal was PAL at 5865 MHz,
with the LO at 5860 MHz. The decoder shifts by 5 MHz and processes a
40 MS/s input. There is no channel scan or HDZero mode in this window.

The [two sessions](https://github.com/m8n6/mt7921e-sdr/blob/dfe8fb0db2cffa39d4f432c7002d091f7ff58e42/docs/RESULTS.md) reached roughly 50 UI updates per second.
The UI takes the newest locked field and can skip older fields under load.
The window and receiver together accounted for about 3.1 logical CPU cores
on average in the lab, estimated from service CPU time over 286.93 seconds
of input. The kernel has a separate 64 MiB ring. This is not a whole-system
utilization measurement. The public window passed offline tests on the RK.
A live run with the newly packaged service remains to be verified.
