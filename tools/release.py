"""Prepares a release from the current build.

    powershell -ExecutionPolicy Bypass -File tools\\idf.ps1 build      (build first)
    python tools/release.py

Reads the version from firmware/CMakeLists.txt (PROJECT_VER) and checks the build is that version, then writes:
- docs/firmware/{bootloader,partition-table,btbridge}.bin + docs/manifest.json: the browser installer
  (docs/index.html, served by GitHub Pages). Flashing the three parts keeps the paired devices and settings.
- dist/btbridge-v<version>.bin: one full image to write at 0x0 with esptool (a fresh install; it also clears
  the paired devices and settings, because the image covers the settings area with blank flash).
Needs Python 3 with esptool (5.x).
"""
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FW = ROOT / "firmware"
BUILD = FW / "build"
PARTS = [  # (offset, file in the build, name in docs/firmware)
    (0x0, BUILD / "bootloader" / "bootloader.bin", "bootloader.bin"),
    (0x8000, BUILD / "partition_table" / "partition-table.bin", "partition-table.bin"),
    (0x10000, BUILD / "btbridge.bin", "btbridge.bin"),
]


def version():
    m = re.search(r'set\(PROJECT_VER\s+"([^"]+)"\)', (FW / "CMakeLists.txt").read_text(encoding="utf-8"))
    if not m:
        sys.exit("PROJECT_VER not found in firmware/CMakeLists.txt")
    return m.group(1)


def built_version():
    """The version inside the built app (esp_app_desc_t, right after the image and first segment headers), so a
    failed build that left an older binary behind is caught."""
    app = BUILD / "btbridge.bin"
    if not app.exists():
        sys.exit("no build found: run  powershell -ExecutionPolicy Bypass -File tools\\idf.ps1 build  first")
    desc = app.read_bytes()[24 + 8:24 + 8 + 48]
    if int.from_bytes(desc[:4], "little") != 0xABCD5432:
        sys.exit(f"{app} has no app description")
    return desc[16:48].split(b"\0")[0].decode()


def main():
    ver = version()
    if built_version() != ver:
        sys.exit(f"the build is version {built_version()}, firmware/CMakeLists.txt says {ver}: build again first")
    for _, src, _ in PARTS:
        if not src.exists():
            sys.exit(f"missing {src}: build first")

    out = ROOT / "docs" / "firmware"
    out.mkdir(parents=True, exist_ok=True)
    for _, src, name in PARTS:
        shutil.copy2(src, out / name)
    manifest = {
        "name": "BTBridge",
        "version": ver,
        "new_install_prompt_erase": True,
        "builds": [{
            "chipFamily": "ESP32-S3",
            "parts": [{"path": f"firmware/{name}", "offset": off} for off, _, name in PARTS],
        }],
    }
    (ROOT / "docs" / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    dist = ROOT / "dist"
    dist.mkdir(exist_ok=True)
    full = dist / f"btbridge-v{ver}.bin"
    args = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "merge-bin", "-o", str(full),
            "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB"]
    for off, src, _ in PARTS:
        args += [hex(off), str(src)]
    subprocess.run(args, check=True, capture_output=True)

    print(f"BTBridge {ver}:")
    print(f"  docs/manifest.json + docs/firmware/ (browser installer; commit these)")
    print(f"  {full.relative_to(ROOT)} ({full.stat().st_size // 1024} KB, full image for esptool; release asset)")
    print(f"Release: commit, export, push the public repository, then")
    print(f"  gh release create v{ver} {full.relative_to(ROOT).as_posix()} --repo ScaleDIN/btbridge --title \"BTBridge {ver}\"")


if __name__ == "__main__":
    main()
