#!/usr/bin/env python3
"""Download pre-built RV32IMA Linux Image (BusyBox initramfs) and build DTB."""

import argparse
import os
import sys
import urllib.request
import zipfile

from make_dtb import build_rv32_dtb

IMAGE_ZIP_URL = (
    "https://raw.githubusercontent.com/cnlohr/mini-rv32ima-images/master/images/"
    "linux-6.1.14-rv32nommu-cnl-1.zip"
)


def download_file(url: str, dest: str) -> None:
    print(f"[prepare_guest] Downloading {url} ...")
    req = urllib.request.Request(url, headers={"User-Agent": "AO901-minivm/1.0"})
    with urllib.request.urlopen(req, timeout=120) as resp, open(dest, "wb") as out:
        while True:
            chunk = resp.read(65536)
            if not chunk:
                break
            out.write(chunk)


def main() -> int:
    parser = argparse.ArgumentParser(description="Prepare RV32IMA Linux guest Image and DTB")
    parser.add_argument("--mem", type=int, default=64, help="Guest RAM in MiB (default: 64)")
    parser.add_argument("--dir", default="guest", help="Guest output directory")
    parser.add_argument("--force", action="store_true", help="Re-download even if Image exists")
    args = parser.parse_args()

    os.makedirs(args.dir, exist_ok=True)
    image_path = os.path.join(args.dir, "Image")
    zip_path = os.path.join(args.dir, "linux-6.1.14-rv32nommu-cnl-1.zip")
    dtb_path = os.path.join(args.dir, "rv32.dtb")

    if args.force or not os.path.isfile(image_path):
        if args.force or not os.path.isfile(zip_path):
            download_file(IMAGE_ZIP_URL, zip_path)
        print(f"[prepare_guest] Extracting {zip_path} ...")
        with zipfile.ZipFile(zip_path, "r") as zf:
            members = zf.namelist()
            target = next((m for m in members if os.path.basename(m) == "Image"), None)
            if target is None:
                print(f"[prepare_guest] Error: 'Image' not found in archive: {members}", file=sys.stderr)
                return 1
            with zf.open(target) as src, open(image_path, "wb") as dst:
                dst.write(src.read())
        print(f"[prepare_guest] Extracted {image_path} ({os.path.getsize(image_path)} bytes)")
    else:
        print(f"[prepare_guest] Using existing {image_path} ({os.path.getsize(image_path)} bytes)")

    dtb_blob = build_rv32_dtb(
        args.mem,
        "earlycon=uart8250,mmio,0x10000000,1000000 console=ttyS0",
    )
    with open(dtb_path, "wb") as f:
        f.write(dtb_blob)
    print(f"[prepare_guest] Generated {dtb_path} ({len(dtb_blob)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
