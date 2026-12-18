#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Loopback-only test of bounded startup reordering and discard accounting."""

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


def packet(seq, size=8192):
    return struct.pack("<4sHHQ", b"SDR1", 0, 8192, seq) + bytes(size)


def exercise(sock, name):
    # Malformed and fragmented packets must not choose the base. The first
    # valid packet may rewind by 1, but the old packet is 201 slots behind.
    burst = [b"bad", packet(1097, 64)] + [packet(n) for n in (1101, 1100, 1102, 900)]
    with (Path("/dev/shm") / name[1:]).open("rb") as f, mmap.mmap(
            f.fileno(), 0, access=mmap.ACCESS_READ) as ring:
        start = time.monotonic()
        for data in burst:
            sock.send(data)
        # Fewer than 128 packets: the 32 ms deadline must publish without
        # another packet. Check the v1 position seqlock before sending more.
        while True:
            seq, run, newest = struct.unpack_from("<3Q", ring, 128)
            if not (seq & 1) and seq == struct.unpack_from("<Q", ring, 128)[0] and (run, newest) == (1, 3):
                break
            if time.monotonic() - start > .75:
                raise AssertionError(f"startup did not publish 3 slots: run={run}, newest={newest}")
            time.sleep(.002)
    sock.send(packet(1099))  # after publication, still in the first second
    for seq in range(1103, 1107):
        time.sleep(.3)       # cross 1 s since startup without triggering an idle reset
        sock.send(packet(seq))
    sock.send(packet(899))   # late, outside the before_start range


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("receiver", type=Path)
    receiver = parser.parse_args().receiver.resolve()
    name = "/stream-startup-" + uuid.uuid4().hex
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind(("127.0.0.1", 0))
            host, port = probe.getsockname()
            sock.connect((host, port))
        cmd = [str(receiver), "--bind", host, "--port", str(port),
               "--rx-threads", "1", "--workers", "1", "--ring-mib", "1", "--name", name, "--report", "1"]
        with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0) as proc:
            try:
                if not select.select([proc.stdout], [], [], 15)[0]:
                    raise TimeoutError("receiver startup timed out")
                ready = proc.stdout.readline()
                if b"serving " not in ready or name.encode() not in ready:
                    raise RuntimeError(ready)
                exercise(sock, name)
                time.sleep(1.1)  # include a full JSON report after the last packet
            finally:
                proc.terminate()
                try:
                    output, _ = proc.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise
    reports = [json.loads(line) for line in output.splitlines() if line.startswith(b"{")]
    if proc.returncode or not reports:
        raise RuntimeError(f"receiver exit={proc.returncode}, output={output!r}")
    result = reports[-1]
    expected = dict(run=1, newest=7, datagrams=12, slices=7, bad=1, pieces=1, late=1,
                    run_base=1100, startup_pending=0, startup_rewind=1, before_start=2,
                    before_start_min_seq=900, before_start_max_seq=1099, events=0, packed=0,
                    lost=0, overruns=0, duplicates=0, socket_drops=0, spare_words=0,
                    stale_slices=0, stale_lines=0, flatten_active=0, flattened=0, saturated=0)
    for key, value in expected.items():
        if result.get(key) != value:
            raise AssertionError(f"expected {key}={value}, got {result}")
    print(json.dumps({"test": "bounded startup", "passed": True, "result": result}))


if __name__ == "__main__":
    main()
