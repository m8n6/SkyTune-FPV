#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run five synthetic 40 MS/s fixtures through UDP, the v1 ring and SkyTune.

Linux loopback only. Generate the fixture directory with make_fixtures --all.
Input is deliberately paced and replayed from memory, so this is a correctness
test rather than a real-time performance measurement.
"""

import argparse
import json
import mmap
from pathlib import Path
import select
import socket
import struct
import subprocess
import time
import uuid

import numpy as np


LOCAL = "127.0.0.1"
SLICE = 2048
PAIRS = 12 * 1024 * 1024
SLOTS = PAIRS // SLICE
BASE = 100_000
COUNTERS = ("datagrams bytes slices packed events lost pieces bad late before_start "
            "duplicates socket_drops spare_words stale_slices stale_lines flattened "
            "saturated overruns").split()
CASES = (("hdz", "720p60"), ("hdz540", "540p60"), ("hdz1080", "1080p30"),
         ("pal", "PAL"), ("ntsc", "NTSC"))


def check(ok, reason):
    if not ok:
        raise AssertionError(reason)


def position(ring):
    # Read both fields with the v1 seqlock, without spinning on a dead writer.
    seq, run, end = struct.unpack_from("<3Q", ring, 128)
    if not seq & 1 and seq == struct.unpack_from("<Q", ring, 128)[0]:
        return run, end
    return None


def counters(ring):
    return dict(zip(COUNTERS, struct.unpack_from("<18Q", ring, 256)))


def feed(sock, ring, iq):
    # The wire word is I in bits 29:16 and Q in 13:0, both signed 14-bit.
    # Reject bad fixtures instead of silently wrapping their upper bits.
    check(iq.min() >= -8192 and iq.max() <= 8191, "fixture exceeds signed 14-bit range")
    wire = np.empty_like(iq)
    np.bitwise_and(iq[:, :, ::-1], 0x3fff, out=wire)
    order = np.arange(SLOTS)
    order[:2] = [1, 0]
    for start in range(0, SLOTS, 16):
        # Always have the first pair ready before triggering the startup timer.
        packets = [struct.pack("<4sHHQ", b"SDR1", 0, 4 * SLICE, BASE + int(i)) +
                   wire[i].tobytes() for i in order[start:start + 16]]
        for i, packet in enumerate(packets):
            if i == 8:
                time.sleep(.0002)
            sock.send(packet)
        # One publication job at a time bounds the queue even on WSL with
        # small socket buffers. The first job awaits the startup deadline.
        target = (1, start + len(packets))
        deadline = time.monotonic() + 2
        while position(ring) != target:
            if time.monotonic() >= deadline:
                raise TimeoutError(f"wanted {target}, got {position(ring)}, {counters(ring)}")
            time.sleep(.0002)

    # These snapshots arrive independently of publication, every ~100 ms.
    expected = dict.fromkeys(COUNTERS, 0)
    expected.update(datagrams=SLOTS, bytes=SLOTS * (16 + 4 * SLICE), slices=SLOTS)
    deadline = time.monotonic() + 2
    while counters(ring) != expected:
        if time.monotonic() >= deadline:
            raise AssertionError(f"unexpected transport counters: {counters(ring)}")
        time.sleep(.002)


def verify_ring(ring, iq, tags, samples):
    check(position(ring) == (1, SLOTS), "unexpected final run or length")
    # Keep no exported views alive across a failing check when the mmap closes.
    expected = (1 << 40) | np.arange(1, SLOTS + 1, dtype="<u8")
    check(np.array_equal(np.frombuffer(ring, "<u8", SLOTS, tags), expected),
          "invalid or missing published slot")
    check(np.array_equal(np.frombuffer(ring, "<i2", PAIRS * 2, samples), iq.ravel()),
          "CS16 round trip changed a sample")


def decode(cli, name, mode):
    args = [str(cli), "--name", name, "--center-hz", "5806000000", "--pairs", str(PAIRS)]
    analog = mode in ("PAL", "NTSC")
    if analog:
        args.append("--analog")
    proc = subprocess.run(args, stdout=subprocess.PIPE, text=True, timeout=30)
    check(proc.returncode == 0, f"{mode} decoder exited {proc.returncode}: {proc.stdout}")
    result = json.loads(proc.stdout)
    required = dict(pairs=PAIRS, packets=SLOTS, gaps=0, errors=0, filtered_packets=0, mode=mode)
    check(all(result[key] == value for key, value in required.items()), result)
    check(result["locked"] is True, result)
    frames, dropped = result["frames"], result["dropped"]
    if analog:
        check(frames >= 2 and dropped == 0 and result["analog_losses"] == 0, result)
    elif mode == "1080p30":
        # The initial 720p60 hypothesis can consume the first mode-change frame.
        check(frames in (8, 9) and dropped in (0, 1), result)
    else:
        check(frames == 18 and dropped == 0, result)
    if mode == "720p60":
        # Exercise actual pixel output independently of the lock counters.
        raw = subprocess.run(args + ["--frames"], capture_output=True, timeout=30, check=True)
        pixels = np.frombuffer(raw.stdout, dtype=np.uint8)
        check(pixels.size == frames * 960 * 720 * 4, "unexpected RGBX byte count")
        rgb = pixels.reshape(-1, 4)[:, :3]
        check(int(rgb.max()) - int(rgb.min()) > 32, "no image contrast")
        result["rgbx_bytes"] = pixels.size
    return result


def replay(receiver, cli, fixture, mode):
    check(fixture.stat().st_size == PAIRS * 4, f"wrong length: {fixture.name}")
    iq = np.fromfile(fixture, dtype="<i2").reshape(SLOTS, SLICE, 2)
    name = "/xr-replay-" + uuid.uuid4().hex
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind((LOCAL, 0))
            address = probe.getsockname()
            sock.connect(address)
        command = [str(receiver), "--bind", LOCAL, "--port", str(address[1]),
                   "--name", name, "--rx-threads", "1", "--workers", "1", "--ring-mib", "64"]
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              bufsize=0) as proc:
            try:
                if not select.select([proc.stdout], [], [], 15)[0]:
                    raise TimeoutError("receiver did not start")
                ready = proc.stdout.readline()
                check(b"serving " in ready and name.encode() in ready, ready)
                with (Path("/dev/shm") / name[1:]).open("rb") as f, mmap.mmap(
                        f.fileno(), 0, access=mmap.ACCESS_READ) as ring:
                    header = struct.unpack_from("<4I5Q", ring)
                    check(header[:5] == (0x4d525453, 1, 4096, SLICE, 8192), "wrong ring layout")
                    tags, samples, size, pid = header[5:]
                    check((size, pid) == (len(ring), proc.pid), "wrong publisher")
                    feed(sock, ring, iq)
                    verify_ring(ring, iq, tags, samples)
                    result = decode(cli, name, mode)
            finally:
                proc.terminate()
                try:
                    proc.wait(5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        check(proc.returncode == 0, f"receiver exited with status {proc.returncode}")
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("receiver", type=Path, help="w1700k-stream executable")
    p.add_argument("cli", type=Path, help="skytune-xr executable")
    p.add_argument("fixtures", type=Path, help="directory generated by make_fixtures --all")
    a = p.parse_args()
    results = [replay(a.receiver.resolve(), a.cli.resolve(), a.fixtures / (stem + ".cs16"), mode)
               for stem, mode in CASES]
    print(json.dumps({"passed": True, "synthetic": True, "cs16_exact": True,
                      "startup_order": [1, 0], "results": results}, separators=(",", ":")))


if __name__ == "__main__":
    main()
