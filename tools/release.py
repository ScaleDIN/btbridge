"""Prepares a release from the current builds of all three variants.

Build all three first (Windows helper shown; plain idf.py takes the same arguments):
    powershell -ExecutionPolicy Bypass -File tools\\idf.ps1 build
    powershell -ExecutionPolicy Bypass -File tools\\idf.ps1 -B firmware\\build_generic -D SDKCONFIG=build_generic/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.generic" build
    powershell -ExecutionPolicy Bypass -File tools\\idf.ps1 -B firmware\\build_tdongle -D SDKCONFIG=build_tdongle/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.tdongle" build
then
    python tools/release.py

Variants: the Pocket-Dongle-S3-0.96 with its screen (firmware/build), the genuine LilyGO T-Dongle-S3 with its screen
(firmware/build_tdongle, CONFIG_BTBRIDGE_TDONGLE) and any other ESP32-S3 board without a screen
(firmware/build_generic, CONFIG_BTBRIDGE_HEADLESS, 4 MB layout). Reads the version from firmware/CMakeLists.txt
(PROJECT_VER), checks each build is that version, then writes:
- docs/firmware/<variant>/{bootloader,partition-table,ota_data_initial,btbridge}.bin + docs/manifest[-tdongle|-generic].json:
  the browser installer (docs/index.html, served by GitHub Pages). Flashing the four parts keeps the paired devices.
  ota_data_initial (blank) makes the board start the app in the first slot: needed after a console update
  (docs/console.html, firmware 1.2.0+) left it running from the second one. btbridge.bin is also what the console
  sends for such an update. Offsets come from each build's flasher_args.json (the app is at 0x20000 since 1.2.0).
- dist/btbridge[-tdongle|-generic]-v<version>.bin: one full image per variant to write at 0x0 with esptool (a fresh install;
  it also clears paired devices and settings, because the image covers the settings area with blank flash).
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
VARIANTS = [  # (name, build dir, flash size, manifest, docs folder, image prefix)
    ("Pocket-Dongle-S3-0.96", FW / "build", "16MB", "manifest.json", "firmware/dongle", "btbridge"),
    ("LilyGO T-Dongle-S3", FW / "build_tdongle", "16MB", "manifest-tdongle.json", "firmware/tdongle",
     "btbridge-tdongle"),
    ("generic ESP32-S3", FW / "build_generic", "4MB", "manifest-generic.json", "firmware/generic", "btbridge-generic"),
]


def parts(build):
    """[(offset, file in the build, name in docs/firmware/<variant>/)] in flash order, as idf.py flash writes them."""
    files = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))["flash_files"]
    out = sorted((int(off, 16), src, Path(src).name) for off, src in files.items())
    names = [dst for _, _, dst in out]
    for need in ("bootloader.bin", "partition-table.bin", "ota_data_initial.bin", "btbridge.bin"):
        if need not in names:
            sys.exit(f"{build.relative_to(ROOT)}: {need} missing from flasher_args.json (two-slot partition table?)")
    return out


def version():
    m = re.search(r'set\(PROJECT_VER\s+"([^"]+)"\)', (FW / "CMakeLists.txt").read_text(encoding="utf-8"))
    if not m:
        sys.exit("PROJECT_VER not found in firmware/CMakeLists.txt")
    return m.group(1)


def built_version(build):
    """The version inside the built app (esp_app_desc_t, right after the image and first segment headers), so a
    failed build that left an older binary behind is caught."""
    app = build / "btbridge.bin"
    if not app.exists():
        sys.exit(f"no build in {build.relative_to(ROOT)}: build it first (see the top of tools/release.py)")
    desc = app.read_bytes()[24 + 8:24 + 8 + 48]
    if int.from_bytes(desc[:4], "little") != 0xABCD5432:
        sys.exit(f"{app} has no app description")
    return desc[16:48].split(b"\0")[0].decode()


def main():
    ver = version()
    for name, build, *_ in VARIANTS:
        if built_version(build) != ver:
            sys.exit(f"{name}: the build is version {built_version(build)}, firmware/CMakeLists.txt says {ver}: "
                     "build again first (see the top of tools/release.py)")

    old = ROOT / "docs" / "firmware"
    for f in old.glob("*.bin"):          # layout before 1.1.0 (one variant, no subfolders)
        f.unlink()
    dist = ROOT / "dist"
    dist.mkdir(exist_ok=True)
    print(f"BTBridge {ver}:")
    images = []
    for name, build, size, manifest_name, folder, prefix in VARIANTS:
        out = ROOT / "docs" / folder
        out.mkdir(parents=True, exist_ok=True)
        PARTS = parts(build)
        for f in out.glob("*.bin"):      # nothing left over from an older layout
            f.unlink()
        for _, src, dst in PARTS:
            shutil.copy2(build / src, out / dst)
        manifest = {
            "name": f"BTBridge ({name})",
            "version": ver,
            "new_install_prompt_erase": True,
            "builds": [{"chipFamily": "ESP32-S3",
                        "parts": [{"path": f"{folder}/{dst}", "offset": off} for off, _, dst in PARTS]}],
        }
        (ROOT / "docs" / manifest_name).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

        full = dist / f"{prefix}-v{ver}.bin"
        args = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "merge-bin", "-o", str(full),
                "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", size]
        for off, src, _ in PARTS:
            args += [hex(off), str(build / src)]
        subprocess.run(args, check=True, capture_output=True)
        images.append(full.relative_to(ROOT).as_posix())
        print(f"  {name}: docs/{manifest_name} + docs/{folder}/, {images[-1]} ({full.stat().st_size // 1024} KB)")
    for doc in (ROOT / "README.md", ROOT / "docs" / "index.html"):   # the esptool example names the current image
        text = doc.read_text(encoding="utf-8")
        new = re.sub(r"btbridge-v\d+\.\d+\.\d+\.bin", f"btbridge-v{ver}.bin", text)
        if new != text:
            doc.write_text(new, encoding="utf-8", newline="")
            print(f"  {doc.relative_to(ROOT).as_posix()}: example command now names btbridge-v{ver}.bin")
    print("Release: commit, export, push the public repository, then")
    print(f"  gh release create v{ver} {' '.join(images)} --repo ScaleDIN/btbridge --title \"BTBridge {ver}\"")


if __name__ == "__main__":
    main()
