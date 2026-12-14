# SPDX-License-Identifier: GPL-2.0-only
"""Run the real Qt client on synthetic +/- full-scale faults and PAL bars."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def main():
    app, bars = (Path(name).resolve() for name in sys.argv[1:])
    check(os.geteuid() != 0, "run the GUI tests as an ordinary user")
    with tempfile.TemporaryDirectory() as name:
        temp = Path(name)
        env = dict(os.environ, XDG_RUNTIME_DIR=name, QT_QPA_PLATFORM="offscreen")
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)

        def run(*args):
            return subprocess.run(
                [app, *args], cwd=temp, env=env, timeout=15, capture_output=True, text=True
            )

        preview = run("--preview")
        check(preview.returncode == 0, preview.stderr)
        for file in ("preview.png", "compact.png", "skytune-rk.png"):
            check((temp / file).stat().st_size > 512, "missing offscreen image")
        data = temp / "generated.qi14"
        with data.open("xb") as out:
            subprocess.run([bars, "PAL", "40000000"], stdout=out, check=True, timeout=12)
        check(data.stat().st_size == 32 * 1024 * 1024, "fixture size")
        ok = run("--replay", data, "1", "2")
        check(ok.returncode == 0, ok.stderr + ok.stdout)
        rows = [
            json.loads(line[8:]) for line in ok.stdout.splitlines() if line.startswith("SESSION ")
        ]
        check(len(rows) == 2, "two independent sessions")
        for row in rows:
            check(
                row["mode"] == "offline"
                and row["ok"]
                and row["shown"] > 1
                and row["processed"] == row["chunks"]
                and row["error"] == 0,
                str(row),
            )
        # Invalid slot and truncated file must both fail, including before connect.
        with data.open("r+b") as out:
            out.write(b"\0\x80")
        bad = run("--replay", data, "1", "1")
        check(bad.returncode == 4 and '"error":4' in bad.stdout, bad.stdout + bad.stderr)
        data.write_bytes(b"short")
        short = run("--replay", data, "1", "1")
        check(short.returncode == 4, short.stdout + short.stderr)
        print("Two PAL loops and two negative cases passed. No adapter or system service used.")


if __name__ == "__main__":
    main()
