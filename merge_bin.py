#!/usr/bin/env python3
"""
merge_bin.py — build one flashable image from a PlatformIO build directory.

PlatformIO writes the bootloader, the partition table, the OTA selector and the
application as separate files, each with its own flash offset. That is fine for
`pio run -t upload`, but tools such as the Espressif Flash Download Tool, ESP32
flashers, or `esptool write_flash 0x0 image.bin` want a single contiguous image.

This script concatenates them at the offsets the *built* partition table declares
(not at offsets hard-coded here), so it stays correct when partitions change.

Two merge modes:
  * plain (default) — pure Python, no dependencies. Each image keeps the header it
    was built with; this is a valid 0x0 image for `esptool write_flash`, the Flash
    Download Tool or an ESP32 flasher.
  * esptool (--esptool) — hands the same files to Espressif's own `merge-bin`, which
    additionally rewrites the flash-parameter byte in the bootloader header and
    refreshes the appended SHA256. Use it when you want byte-for-byte parity with
    Espressif tooling.

Usage
-----
    python3 merge_bin.py                       # env from platformio.ini default_envs
    python3 merge_bin.py --env cyd2usb         # explicit env
    python3 merge_bin.py --pad 4MB             # pad the image to a full 4 MB
    python3 merge_bin.py -o dist/cyd.bin -v    # custom output, verbose

Output defaults to `<build>/<custom_merge_output>` from the environment's `platformio.ini`
section - one binary per target platform, e.g. `esp32-vault-cyd.bin`. When the option is
absent it falls back to `esp32-vault-<env>.bin`, so a newly added board is named sensibly
before anyone configures it. The script prints the exact esptool command for the file it
wrote. Exit codes: 0 ok, 1 failure, 2 usage.

It also works as a PlatformIO extra script:

    [env]
    extra_scripts = merge_bin.py

In that role it registers a post-action on the firmware binary, so `pio run` emits
both `firmware.bin` and `firmware_merged.bin` — which is what the GitHub workflow
uploads. As a plain script it does the same thing on demand.
"""

from __future__ import annotations

import argparse
import configparser
import hashlib
import os
import shutil
import struct
import subprocess
import sys

APP_TYPE = 0x00
DATA_TYPE = 0x01
APP_SUBTYPES = {0x00, 0x20, 0x30} | set(range(0x10, 0x20))   # factory, test, OTA 0..15
OTA_SUBTYPE = 0x00                                          # data / ota

PARTITION_MAGIC = 0x50AA
PARTITION_ENTRY = 32

# where the second-stage bootloader lives, per chip family
BOOTLOADER_OFFSETS = {
    "esp32":    0x1000,
    "esp32s2":  0x1000,
    "esp32s3":  0x0,
    "esp32c3":  0x0,
    "esp32c6":  0x0,
    "esp32c2":  0x0,
    "esp32h2":  0x0,
    "esp32p4":  0x0,
}

PARTITION_TABLE_OFFSET = 0x8000     # same on every ESP32 family chip

SIZE_SUFFIXES = {"K": 1024, "M": 1024 ** 2, "G": 1024 ** 3}


def parse_size(text: str) -> int:
    text = text.strip().upper()
    if text.endswith("B"):
        text = text[:-1]
    if text and text[-1] in SIZE_SUFFIXES:
        return int(float(text[:-1]) * SIZE_SUFFIXES[text[-1]])
    return int(text, 0)


def read_ini(path: str, env: str | None) -> tuple[dict, str]:
    """Flatten [env] plus [env:<name>]; returns (settings, env name)."""
    cfg = configparser.ConfigParser(inline_comment_prefixes=(";", "#"))
    if not cfg.read(path):
        raise SystemExit(f"error: {path} not found (run from the project root)")

    default_env = cfg.get("platformio", "default_envs", fallback="").strip()
    if not env:
        env = default_env.split(",")[0].strip() or "cyd2usb"

    settings: dict[str, str] = dict(cfg.items("env")) if cfg.has_section("env") else {}
    section = f"env:{env}"
    if not cfg.has_section(section):
        available = [s.split(":", 1)[1] for s in cfg.sections() if s.startswith("env:")]
        raise SystemExit(f"error: no [{section}] in {path}; known envs: {', '.join(available) or 'none'}")
    settings.update(dict(cfg.items(section)))
    return settings, env


def parse_partitions(path: str) -> list[dict]:
    """Decode a partitions.bin into [{name, type, subtype, offset, size}]."""
    with open(path, "rb") as f:
        blob = f.read()

    entries = []
    for base in range(0, len(blob) - PARTITION_ENTRY + 1, PARTITION_ENTRY):
        magic, ptype, subtype, offset, size = struct.unpack_from("<HBBII", blob, base)
        if magic != PARTITION_MAGIC:
            break
        name = blob[base + 12:base + 28].split(b"\x00", 1)[0].decode("ascii", "replace")
        entries.append({"name": name, "type": ptype, "subtype": subtype,
                        "offset": offset, "size": size})

    if not entries:
        raise SystemExit(f"error: {path} contains no partition entries")
    return entries


def pick_partitions(entries: list[dict]) -> tuple[dict, dict | None]:
    app = next((e for e in entries if e["type"] == APP_TYPE and e["subtype"] in APP_SUBTYPES), None)
    if app is None:
        raise SystemExit("error: the partition table has no application partition")

    ota = next((e for e in entries if e["type"] == DATA_TYPE and e["subtype"] == OTA_SUBTYPE), None)
    return app, ota


def find_boot_app0(explicit: str | None) -> str | None:
    """The OTA selector image PlatformIO does not always copy into the build dir."""
    if explicit:
        return explicit if os.path.exists(explicit) else None

    for base in (os.path.expanduser("~/.platformio/packages"), os.environ.get("PLATFORMIO_PACKAGES_DIR", "")):
        if not base:
            continue
        for root, _dirs, files in os.walk(base):
            if "boot_app0.bin" in files:
                return os.path.join(root, "boot_app0.bin")
    return None


def sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="Merge PlatformIO build artifacts into one flashable image.")
    ap.add_argument("--env", help="PlatformIO environment (default: default_envs from platformio.ini)")
    ap.add_argument("--project-dir", default=".", help="project root (default: current directory)")
    ap.add_argument("--build-dir", help="override the build directory (default: <project>/.pio/build/<env>)")
    ap.add_argument("-o", "--output",
                    help="output file (default: <build>/<custom_merge_output from platformio.ini, "
                         "else firmware_merged.bin>)")
    ap.add_argument("--pad", metavar="SIZE", help="pad the image to this size, e.g. 4MB (default: exact size)")
    ap.add_argument("--flash-mode", help="override the flash mode reported in the esptool hint")
    ap.add_argument("--flash-freq", help="override the flash frequency in the esptool hint")
    ap.add_argument("--flash-size", help="override the flash size in the esptool hint")
    ap.add_argument("--no-boot-app0", action="store_true", help="leave the OTA selector area blank")
    ap.add_argument("--boot-app0", help="path to boot_app0.bin")
    ap.add_argument("--esptool", nargs="?", const="auto", metavar="PATH",
                    help="merge with Espressif's esptool instead (PATH, or 'auto' to find it)")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args(argv)

    ini = os.path.join(args.project_dir, "platformio.ini")
    settings, env = read_ini(ini, args.env)
    build = args.build_dir or os.path.join(args.project_dir, ".pio", "build", env)

    board = settings.get("board", "")
    chip = next((c for c in BOOTLOADER_OFFSETS if board.startswith(c)), None)
    if chip is None:
        raise SystemExit(f"error: cannot tell the chip from board '{board}'")
    boot_offset = BOOTLOADER_OFFSETS[chip]

    flash_mode = args.flash_mode or settings.get("board_build.flash_mode", "dio")
    flash_size = args.flash_size or settings.get("board_upload.flash_size") or settings.get("board_build.flash_size", "4MB")
    flash_freq = args.flash_freq or settings.get("board_build.f_flash") or "40m"

    images: list[tuple[int, str, str]] = []      # (offset, path, label)

    def need(name: str, label: str) -> str | None:
        path = os.path.join(build, name)
        if not os.path.exists(path):
            print(f"error: {label} missing: {path}", file=sys.stderr)
            return None
        return path

    bl = need("bootloader.bin", "bootloader")
    pt = need("partitions.bin", "partition table")
    fw = need("firmware.bin", "application image")
    if not (bl and pt and fw):
        print(f"\nBuild it first:\n    pio run -e {env}\n", file=sys.stderr)
        return 1

    images.append((boot_offset, bl, f"bootloader ({chip})"))
    images.append((PARTITION_TABLE_OFFSET, pt, "partition table"))

    app, ota = pick_partitions(parse_partitions(pt))
    if ota and not args.no_boot_app0:
        sel = find_boot_app0(args.boot_app0)
        if sel:
            images.append((ota["offset"], sel, "OTA selector (boot_app0)"))
        else:
            print("[warn] boot_app0.bin not found; the OTA selector area stays blank and the "
                  "bootloader will fall back to trying every partition", file=sys.stderr)

    images.append((app["offset"], fw, f"application ({app['name']})"))

    # ---- layout checks before a single byte is written ----
    images.sort(key=lambda t: t[0])
    end_of = 0
    for offset, path, label in images:
        size = os.path.getsize(path)
        if offset < end_of:
            print(f"error: {label} at 0x{offset:x} overlaps the previous image "
                  f"(ends 0x{end_of:x})", file=sys.stderr)
            return 1
        if offset + size > app["offset"] + app["size"] and label.startswith("application"):
            print(f"error: the application ({size} bytes) does not fit the partition "
                  f"({app['size']} bytes)", file=sys.stderr)
            return 1
        end_of = offset + size

    # the workflow uploads this name, so it lives in platformio.ini ([env]
    # custom_merge_output) rather than being hardcoded in two repositories' worth
    # of files that drift apart
    # per-platform naming: [env:<name>] custom_merge_output, else esp32-vault-<env>.bin
    out_name = settings.get("custom_merge_output") or f"esp32-vault-{env}.bin"
    out = args.output or os.path.join(build, out_name)

    if args.esptool:
        tool = args.esptool
        if tool == "auto":
            tool = shutil.which("esptool") or shutil.which("esptool.py") or ""
            if not tool:
                for base in (os.path.expanduser("~/.platformio/packages"), os.environ.get("PLATFORMIO_PACKAGES_DIR", "")):
                    candidate = os.path.join(base, "tool-esptool", "esptool")
                    if base and os.path.exists(candidate):
                        tool = candidate
                        break
        if not tool:
            print("error: --esptool given but no esptool binary was found", file=sys.stderr)
            return 1

        os.makedirs(os.path.dirname(os.path.abspath(out)) or ".", exist_ok=True)
        cmd = [tool, "--chip", chip, "merge-bin", "-o", out,
               "--flash-mode", flash_mode, "--flash-freq", flash_freq, "--flash-size", flash_size]
        if args.pad:
            cmd += ["--pad-to-size", args.pad]
        for offset, path, _label in images:
            cmd += [f"0x{offset:x}", path]

        if args.verbose:
            print("running:", " ".join(cmd))
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode != 0:
            print(f"error: esptool failed\n{result.stdout}\n{result.stderr}", file=sys.stderr)
            return 1

        size = os.path.getsize(out)
        print(f"merged {len(images)} images into {out} (esptool merge-bin)")
        for offset, path, label in images:
            print(f"  0x{offset:08x}  {os.path.getsize(path):>9}  {label}")
        print(f"  {'':>10}  {size:>9}  total ({size / 1024 / 1024:.2f} MB)")
        print(f"  sha256 {sha256(out)}")
        print("\nnote: esptool rewrote the flash-parameter byte and the image SHA256, so this file\n"
              "      differs from the plain merge in the image headers only")
        print("\nflash it with:\n"
              f"  {os.path.basename(tool)} --chip {chip} -p <PORT> -b 460800 write_flash \\\n"
              f"      --flash_mode {flash_mode} --flash_freq {flash_freq} --flash_size {flash_size} \\\n"
              f"      0x0 {out}")
        return 0

    # ---- build the image ----
    total = end_of
    if args.pad:
        pad = parse_size(args.pad)
        if pad < total:
            print(f"error: --pad {args.pad} is smaller than the image ({total} bytes)", file=sys.stderr)
            return 1
        total = pad

    blob = bytearray(b"\xff" * total)
    for offset, path, _label in images:
        with open(path, "rb") as f:
            data = f.read()
        blob[offset:offset + len(data)] = data

    os.makedirs(os.path.dirname(os.path.abspath(out)) or ".", exist_ok=True)
    with open(out, "wb") as f:
        f.write(blob)

    # ---- verify by reading the regions back out of the merged file ----
    with open(out, "rb") as f:
        merged = f.read()
    for offset, path, label in images:
        with open(path, "rb") as f:
            expected = f.read()
        if merged[offset:offset + len(expected)] != expected:
            print(f"error: verification failed for {label}", file=sys.stderr)
            return 1

    print(f"merged {len(images)} images into {out}")
    print(f"  {'offset':>10}  {'size':>9}  image")
    for offset, path, label in images:
        print(f"  0x{offset:08x}  {os.path.getsize(path):>9}  {label}")
    if total > end_of:
        print(f"  0x{end_of:08x}  {total - end_of:>9}  padding (0xff)")
    print(f"  {'':>10}  {total:>9}  total ({total / 1024 / 1024:.2f} MB)")
    print(f"  sha256 {sha256(out)}")

    if args.verbose:
        print(f"\npartition table: {pt}")
        for e in parse_partitions(pt):
            print(f"  0x{e['offset']:08x}  {e['size']:>9}  {e['name']} (type {e['type']}, sub {e['subtype']:#04x})")

    print("\nflash it with:\n"
          f"  esptool.py --chip {chip} -p <PORT> -b 460800 write_flash \\\n"
          f"      --flash_mode {flash_mode} --flash_freq {flash_freq} --flash_size {flash_size} \\\n"
          f"      0x0 {out}")
    return 0


# -----------------------------------------------------------------------------
# PlatformIO extra_scripts integration
#
#   [env]
#   extra_scripts = merge_bin.py
#
# SCons executes this file with Import() available; run it from a shell and that
# name does not exist. Registering a post-action here means `pio run` always leaves
# a merged image next to firmware.bin, which is what CI uploads.
# -----------------------------------------------------------------------------
_IN_SCONS = False
try:
    Import("env")               # noqa: F821  (provided by SCons)
    _IN_SCONS = True
except Exception:
    _IN_SCONS = False

if _IN_SCONS:
    # SCons does not define __file__ for extra scripts, so fall back to the copy in
    # the project root (which is where [env] extra_scripts points anyway)
    _SCRIPT = globals().get("__file__", "")

    def _merge_after_build(source, target, env):        # noqa: ARG001, F811
        try:
            project = env.subst("$PROJECT_DIR")         # noqa: F821
            script = _SCRIPT or os.path.join(project, "merge_bin.py")
            cmd = [sys.executable, script,
                   "--project-dir", project,
                   "--env", env.subst("$PIOENV")]       # noqa: F821
            print("merge_bin: building the merged image")
            if subprocess.call(cmd) != 0:
                print("merge_bin: FAILED - the firmware itself built fine")
        except Exception as exc:                        # never fail the build
            print(f"merge_bin: skipped ({exc})")

    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", _merge_after_build)   # noqa: F821
    print("merge_bin: registered a post-build merge step")

if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except KeyboardInterrupt:
        sys.exit(130)
