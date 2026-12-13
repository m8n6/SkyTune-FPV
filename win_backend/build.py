"""Build and test the receiver DLLs in a VS 2022 x64 shell, without opening USB."""
from hashlib import sha256
from pathlib import Path
import ctypes as ct
import re
import shutil
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
FORK = ROOT / "BirriaSDR-windows"
MAIN = ROOT / "BirriaSDR"
USB = HERE / "libusb"
DIST = HERE / "dist"
OBJ = HERE / "obj"
SRC = OBJ / "source"


def run(*args, cwd=OBJ):
    subprocess.run(args, cwd=cwd, check=True)


def check(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def pinned(path, rev):
    check((path / ".git").exists(),
          f"missing {path.name} checkout. Run git submodule update --init --depth 1 at the repository root.")
    check(subprocess.check_output(["git", "-C", path, "rev-parse", "HEAD"], text=True).strip() == rev,
          f"unexpected {path.name} revision")
    run("git", "-C", path, "diff", "--exit-code", "--quiet", "HEAD", "--")


def edit(path, old, new):
    text = path.read_text(encoding="utf-8")
    check(text.count(old) == 1, f"expected one match for {old!r} in {path}")
    path.write_text(text.replace(old, new), encoding="utf-8")


def checksum(data):
    # The upstream rebuild_firmware.py PDA checksum.
    acc = 0
    for word, in struct.iter_unpack("<I", data):
        acc = (acc >> 1) ^ (((acc & 0x10921111).bit_count() & 1) << 31) ^ word
    return acc


def image(path, digest):
    data = bytes(int(v, 16) for v in re.findall(r"0x([\da-f]{2})", path.read_text(encoding="utf-8")))
    check(sha256(data).hexdigest() == digest and not checksum(data), f"{path} image mismatch")
    return data


def prepare():
    # Only the staging tree is edited. The Windows variant has its own per-rate
    # producer poll guard. Keep that logic, so replacing the whole image with
    # Linux upstream's would be inappropriate. Backport the fixed descriptor
    # from #20 with both linked source headers pinned, retaining all branches.
    for directory in ("src", "tests", "include", "firmware"):
        shutil.copytree(FORK / directory, SRC / directory, dirs_exist_ok=True)
    header = Path("src/chips/mt7921_image.h")
    orig = image(FORK / header, "0251b8edbd19b949ddb9ae6d1749e6ee9e7ac39db148dc3fca264eabd9375faa")
    donor = image(MAIN / header, "164e6190cf82289534358e3c08bfea7a7defe0e002ea894f11e027e724d27251")
    # One non-relative load32 of the descriptor's two segment lengths.
    before = bytes.fromhex("46 10 02 c6 58 10 80 04")
    after = bytes.fromhex("46 10 03 06 58 10 80 00")
    check(orig.count(before) == donor.count(after) == 1, "ambiguous descriptor")
    i, j = orig.index(before), donor.index(after)
    check((i, j) == (1018, 1002) and orig[i-80:i] == donor[j-80:j] and
          orig[i+8:i+32] == donor[j+8:j+32], "descriptor context mismatch")
    data = orig[:-4].replace(before, after) + bytes(4)
    data = data[:-4] + struct.pack("<I", checksum(data))
    check(len(data) == len(orig) == 1664 and not checksum(data), "invalid rebuilt image")
    check(data[:i] == orig[:i] and data[i+8:-4] == orig[i+8:-4], "unexpected code diff")
    digest = sha256(data).hexdigest()
    check(digest == "606554fc2f82419861c634627e3bcbc664e49edb0cd0faeb7f8ef434f1db560f",
          "unexpected SHA-256 after the #20 DMA backport")
    contents = (FORK / header).read_text(encoding="utf-8")
    contents = re.sub(r"SHA256: [\da-f]+", "SHA256: " + digest, contents)
    contents = contents.replace("Generated from firmware/iq_stream.S by tools/rebuild_firmware.py.",
                                "Backported upstream DMA lengths by win_backend/build.py.")
    block = "\n".join("    " + ", ".join(f"0x{x:02x}" for x in data[k:k+16]) + ","
                      for k in range(0, len(data), 16))
    contents = contents.split(" = {\n")[0] + " = {\n" + block + "\n};\n#endif\n"
    (SRC / header).write_text(contents, encoding="utf-8")
    image(SRC / header, digest)
    edit(SRC / "firmware/iq_stream.S", "((44 << 16) | (1 << 14) | (PAYLOAD_BYTES + 4))",
         "((48 << 16) | (1 << 14) | PAYLOAD_BYTES)")
    edit(SRC / "firmware/iq_stream.S",
         "USB consumes four extra trailer bytes, discarded by the host. The\n"
         "     * last packet reads these from the adjacent, mapped SRAM word.",
         "The extra four bytes now come from the zeroed header slot.")
    edit(SRC / "src/internal.h", "#define BS_FRAME_BYTES (44u + BS_PAYLOAD_BYTES + 4u)",
         "#define BS_HEADER_BYTES 48u\n#define BS_FRAME_BYTES (BS_HEADER_BYTES + BS_PAYLOAD_BYTES)")
    # The Linux-only second decoder (10/20 MSps) is unused by the Windows fork.
    framer = Path("src/chips/mt7921_frame.c")
    (SRC / framer).write_text((MAIN / framer).read_text(encoding="utf-8").split("/* The packer used at 10")[0],
                              encoding="utf-8")
    edit(SRC / "tests/test_core.c", "frame + BS_FRAME_BYTES - 4, 0xffffffff); /* Trailer is not I/Q. */",
         "frame + 44, 0xffffffff); /* Header padding is not I/Q. */")
    edit(SRC / "tests/test_stream.c", "bytes + 44 + offset", "bytes + BS_HEADER_BYTES + offset")
    edit(SRC / "src/usb_stream.c", "clock_gettime(CLOCK_REALTIME, &deadline);",
         "if (!timespec_get(&deadline, TIME_UTC)) return BIRRIASDR_ERROR_STATE;")
    print(f"Firmware backport 0x{i:x} (donor 0x{j:x}), SHA256 {digest}")
    return data


BASE = ["cl.exe", "/nologo", "/O2", "/utf-8", "/MT", "/MP4", "/DNDEBUG",
        "/D_CRT_SECURE_NO_WARNINGS", "/D_WIN32_WINNT=0x0601", "/I" + str(USB / "libusb")]
FLAGS = BASE + ["/std:c11", "/experimental:c11atomics", "/DWIN32_LEAN_AND_MEAN",
                "/DNOMINMAX", "/D_POSIX_C_SOURCE=200809L", "/I" + str(SRC / "src"),
                "/I" + str(SRC / "include")]


def build_usb():
    lib = USB / "libusb"
    units = ["core", "descriptor", "hotplug", "io", "strerror", "sync",
             "os/events_windows", "os/threads_windows", "os/windows_common",
             "os/windows_usbdk", "os/windows_winusb"]
    out = OBJ / "usb"
    out.mkdir(exist_ok=True)
    run("rc.exe", "/nologo", "/i", lib, "/folibusb.res", lib / "libusb-1.0.rc", cwd=out)
    run(*BASE, "/I" + str(USB / "msvc"), "/LD", *(lib / (u + ".c") for u in units),
        "libusb.res", "/link", "/def:" + str(lib / "libusb-1.0.def"),
        "/out:" + str(DIST / "libusb-1.0.dll"), "/implib:" + str(OBJ / "libusb-1.0.lib"),
        "advapi32.lib", "user32.lib", "setupapi.lib", "ole32.lib", cwd=out)


def backend():
    header = SRC / "include/birriasdr.h"
    names = re.findall(r"^(?:int |const char \*|uint(?:32|64)_t )(birriasdr_\w+)\(",
                       header.read_text(encoding="utf-8"), re.M)
    check(len(names) >= 30, "unexpected API count")
    (OBJ / "birria.def").write_text("LIBRARY birriasdr\nEXPORTS\n" + "\n".join(names) + "\n")
    cmake = (FORK / "CMakeLists.txt").read_text(encoding="utf-8").split("set(BIRRIASDR_SOURCES")[1].split(")")[0]
    units = [SRC / u for u in cmake.split()]
    objects = [p.stem + ".obj" for p in units]
    run(*FLAGS, "/c", *units)
    run("link.exe", "/nologo", "/dll", "/def:birria.def", "/out:" + str(DIST / "birriasdr.dll"),
        "/implib:birriasdr.lib", *objects, "libusb-1.0.lib", "bcrypt.lib")
    shutil.copyfile(header, DIST / "birriasdr.h")
    shutil.copyfile(USB / "COPYING", DIST / "libusb-COPYING.txt")
    shutil.copyfile(FORK / "LICENSE", DIST / "BirriaSDR-LICENSE.txt")
    shutil.copyfile(FORK / "NOTICE", DIST / "BirriaSDR-NOTICE.txt")
    for path in (FORK / "LICENSES").glob("*.txt"):
        shutil.copyfile(path, DIST / path.name)
    return names, objects


def verify(names, data, objects):
    libusb = ct.CDLL(str(DIST / "libusb-1.0.dll"))
    libusb.libusb_get_version.restype = ct.POINTER(ct.c_uint16)
    version = libusb.libusb_get_version()[:3]
    check(version == [1, 0, 30], "unexpected libusb")
    dll = ct.CDLL(str(DIST / "birriasdr.dll"))
    for name in names:
        getattr(dll, name)
    dll.birriasdr_get_version.restype = ct.c_char_p
    print("DLL exports:", len(names), "version", dll.birriasdr_get_version(), "libusb", version)
    check((DIST / "birriasdr.dll").read_bytes().count(data) == 1, "inconsistent embedded image")
    for target, deps in [("test_core", objects), ("test_tune", objects), ("test_rf", objects),
                         ("test_detect", ["mt7921_detect.obj", "io.obj"]),
                         ("test_filter", ["mt7921_filter.obj", "io.obj"]),
                         ("test_chain", ["mt7921_chain.obj", "io.obj"]),
                         ("test_live_gain", objects), ("test_usb_stream", objects),
                         ("test_stream", ["device.obj", "stream.obj", "io.obj", "mt7921_frame.obj",
                                          "decimate.obj"]), ("test_r4", objects)]:
        path = (HERE if target == "test_r4" else SRC / "tests") / (target + ".c")
        run(*FLAGS, path, *deps, "libusb-1.0.lib", "bcrypt.lib", "/Fe" + target + ".exe")
        args = [SRC / "tests/python-channel6.trace"] if target == "test_rf" else []
        shutil.copyfile(DIST / "libusb-1.0.dll", OBJ / "libusb-1.0.dll")
        run(OBJ / (target + ".exe"), *args)
        print(target, "PASS", flush=True)


if __name__ == "__main__":
    check(sys.version_info >= (3, 10) and sys.maxsize > 2**32, "use x64 Python 3.10 or later")
    for tool in ("cl.exe", "link.exe", "rc.exe", "git.exe"):
        check(shutil.which(tool), f"missing {tool}. Check your VS x64 shell, Windows SDK and Git installation.")
    OBJ.mkdir(exist_ok=True)
    DIST.mkdir(exist_ok=True)
    pinned(FORK, "c138fb82c30f2a9126635fa80e015c152da7ab88")
    pinned(MAIN, "3b227724d7a8ea9f447248b45ce8c586f818ed5f")
    pinned(USB, "87a55632db62c9bdc58cd31d3ccfa673f1bb017f")
    data = prepare()
    build_usb()
    names, objects = backend()
    verify(names, data, objects)
