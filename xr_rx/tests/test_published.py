#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Linux loopback regression for the actual w1700k-stream v1 shared ring."""

import argparse
import json
import mmap
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import time
import uuid


LOCAL = "127.0.0.1"
SAMPLES = 2048
RAW_SIZE = SAMPLES * 4
EVENT = 1 << 63
# Offsets in struct w1700k_stream_header (v1, 64-bit little-endian Linux).
HEARTBEAT, POSITION, COUNTERS, RESTART = 56, 128, 256, 496
FIELDS = ("datagrams bytes slices packed events lost pieces bad late before_start "
          "duplicates socket_drops spare_words stale_slices stale_lines flattened "
          "saturated overruns").split()


def check(actual, expected, label):
    if actual != expected:
        raise AssertionError(f"{label}: got {actual!r}, expected {expected!r}")


def poll(read, ready, label, timeout=3):
    deadline = time.monotonic() + timeout
    while True:
        value = read()
        if ready(value):
            return value
        if time.monotonic() >= deadline:
            raise AssertionError(f"timeout waiting for {label}: last value {value!r}")
        time.sleep(.002)


def output_line(proc, ready, timeout):
    deadline = time.monotonic() + timeout
    last = b""
    while time.monotonic() < deadline:
        if not select.select([proc.stdout], [], [], max(0, deadline - time.monotonic()))[0]:
            break
        line = proc.stdout.readline()
        if not line:
            raise RuntimeError(f"receiver exited ({proc.poll()}), last output {last!r}")
        last = line
        if ready(line):
            return line
    raise AssertionError(f"receiver output timeout, last line {last!r}")


def word(ring, offset):
    return struct.unpack_from("<Q", ring, offset)[0]


def position(ring):
    seq, run, newest = struct.unpack_from("<3Q", ring, POSITION)
    if not (seq & 1) and seq == word(ring, POSITION):
        return run, newest
    return None


def packet(sequence, payload, size=RAW_SIZE):
    return struct.pack("<4sHHQ", b"SDR1", 0, size, sequence) + payload


def raw(sequence):
    # Include both signed limits, the sequence number and a sample-dependent ramp.
    pairs = [(sequence, -sequence), (-8192, 8191), (8191, -8192), (0, -1)]
    pairs.extend((n - 1024, 1024 - n) for n in range(4, SAMPLES))
    wire = b"".join(struct.pack("<HH", q & 0x3fff, i & 0x3fff) for i, q in pairs)
    published = b"".join(struct.pack("<hh", i, q) for i, q in pairs)
    return packet(sequence, wire), published


def exercise(proc, ring, sources):
    header = struct.unpack_from("<4I5Q", ring)
    check(header[:5], (0x4d525453, 1, 4096, SAMPLES, 128), "ring layout")
    tags, samples, total, pid = header[5:]
    check((total, pid), (len(ring), proc.pid), "ring identity")
    counts = dict.fromkeys(FIELDS, 0)

    def burst(run, base, extras=False):
        # Construct everything before sending so the startup pair is back-to-back.
        slots = [raw(base + n) for n in range(7 if extras else 4)]
        order = [1, 0, 2, 3]
        if extras:
            slots[3] = packet(base + 3, b"event", 5), None
            order += [4, 5, 6, 2]
        # The kernel hashes both source ports onto the service's SO_REUSEPORT group.
        # Keep duplicates on the same flow. Two ports need not hash to different CPUs.
        batch = [(sources[n % 2], slots[n][0]) for n in order]
        if extras:
            batch.insert(4, (sources[0], packet(base + 4, bytes(64))))
        for sock, data in batch:
            sock.send(data)
        counts["datagrams"] += len(batch)
        counts["bytes"] += sum(len(data) for _, data in batch)
        counts["slices"] += len(slots) - int(extras)
        for key in ("events", "pieces", "duplicates"):
            counts[key] += int(extras)

        target = (run, len(slots))
        poll(lambda: position(ring), lambda p: p == target, f"published {target}")
        for n, (_, expected) in enumerate(slots):
            tag = (run << 40) | (n + 1) | (EVENT if expected is None else 0)
            offset = tags + n * 8
            check(word(ring, offset), tag, f"run {run} slot {n} tag")
            if expected is not None:
                start = samples + n * RAW_SIZE
                actual = ring[start:start + RAW_SIZE]
                if actual != expected:
                    first = next(i for i, pair in enumerate(zip(actual, expected))
                                 if pair[0] != pair[1])
                    raise AssertionError(f"run {run} slot {n} IQ mismatch at byte {first}")
            check(word(ring, offset), tag, f"run {run} slot {n} stable tag")
        check(position(ring), target, "stable frontier")
        # Counters are refreshed independently, about every 100 ms.
        def counters():
            return dict(zip(FIELDS, struct.unpack_from("<18Q", ring, COUNTERS)))
        poll(counters, lambda c: c == counts, f"run {run} counters {counts}")

    burst(1, 100, extras=True)
    time.sleep(1.1)
    second = time.monotonic()
    burst(2, 200)
    # Sole control writer. Two scheduler heartbeats ensure a restart was observed.
    struct.pack_into("<Q", ring, RESTART, word(ring, RESTART) + 1)
    for _ in range(2):
        old = word(ring, HEARTBEAT)
        poll(lambda: word(ring, HEARTBEAT), lambda v: v > old, "scheduler heartbeat")
    if time.monotonic() - second >= .9:
        raise AssertionError("restart took too long to distinguish from a 1 s idle reset")
    burst(3, 300)
    expected = {k: v for k, v in counts.items() if k != "bytes"}
    expected.update(run=3, newest=4, run_base=300, flatten_active=0)
    line = output_line(proc, lambda s: s.startswith(b"{") and
                       json.loads(s).get("datagrams") == counts["datagrams"], 4)
    report = json.loads(line)
    for key, value in expected.items():
        check(report.get(key), value, f"JSON {key}")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("receiver", type=Path)
    args = parser.parse_args()
    name = "/xr-published-" + uuid.uuid4().hex
    path = Path("/dev/shm") / name[1:]
    udp = lambda: socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    with udp() as a, udp() as b:
        with udp() as probe:
            probe.bind((LOCAL, 0))
            address = probe.getsockname()
            for source in (a, b):
                source.bind((LOCAL, 0))
                source.connect(address)
        command = [str(args.receiver.resolve()), "--bind", LOCAL, "--port", str(address[1]),
                   "--rx-threads", "2", "--workers", "2", "--ring-mib", "1",
                   "--name", name, "--report", "1"]
        # Even an unrelated object without a valid publisher header must survive.
        with path.open("xb") as other:
            other.write(b"unrelated")
        try:
            collision = subprocess.run(command, capture_output=True, timeout=5)
            check(collision.returncode, 1, "collision rejected")
            check(path.read_bytes(), b"unrelated", "existing object preserved")
        finally:
            path.unlink(missing_ok=True)
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              bufsize=0) as proc:
            try:
                output_line(proc, lambda s: b"serving " in s and os.fsencode(name) in s, 15)
                with path.open("r+b") as f, mmap.mmap(f.fileno(), 0) as ring:
                    result = exercise(proc, ring, (a, b))
            finally:
                proc.terminate()
                try:
                    proc.wait(5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise
            check(proc.returncode, 0, "receiver shutdown")
            check(path.exists(), False, "receiver unlinked test ring")
    print(json.dumps({"test": "published IQ loopback", "passed": True, "result": result}))


if __name__ == "__main__":
    main()
