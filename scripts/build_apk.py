#!/usr/bin/env python3
"""Repackage, zipalign, and sign Drawpile APK with embedded MCP bridge & background/lockscreen FGS."""

import os
import shutil
import subprocess
import zipfile
from pathlib import Path

SRC_APK = Path("/storage/emulated/0/Download/1DMP/Programs/Drawpile-2.3.1-30-36-arm64-v8a.apk")
INSPECT_DIR = Path(os.environ.get("HOME", "/data/user/0/com.agy/files")) / "tmp" / "drawpile_inspect"
PATCHED_MANIFEST = INSPECT_DIR / "AndroidManifest.patched.xml"
PATCHED_DEX = INSPECT_DIR / "classes.patched.dex"
PATCHED_SO = INSPECT_DIR / "libdrawpile_mcp_arm64-v8a.so"
CLASSES2_DEX = INSPECT_DIR / "classes2.dex"

UNSIGNED_APK = INSPECT_DIR / "drawpile-unsigned.apk"
ALIGNED_APK = INSPECT_DIR / "drawpile-aligned.apk"
SIGNED_DOWNLOAD_APK = Path("/storage/emulated/0/Download/1DMP/Programs/Drawpile-2.3.1-30-36-arm64-v8a-mcp-signed.apk")
SIGNED_MOD_APK = Path("/storage/emulated/0/Documents/Mod/Drawpile-2.3.1-30-36-arm64-v8a-mcp-signed.apk")
KEYSTORE = Path("/data/user/0/com.agy/files/.config/.android/debug.keystore")


def main() -> None:
    for p in (SRC_APK, PATCHED_MANIFEST, PATCHED_DEX, PATCHED_SO, CLASSES2_DEX, KEYSTORE):
        if not p.exists():
            raise FileNotFoundError(f"Missing required file: {p}")

    manifest_bytes = PATCHED_MANIFEST.read_bytes()
    dex_bytes = PATCHED_DEX.read_bytes()
    so_bytes = PATCHED_SO.read_bytes()

    classes_compress_type = zipfile.ZIP_STORED
    so_compress_type = zipfile.ZIP_DEFLATED
    print(f"Repackaging {SRC_APK.name} -> {UNSIGNED_APK} ...")
    with zipfile.ZipFile(SRC_APK, "r") as zin, zipfile.ZipFile(UNSIGNED_APK, "w") as zout:
        for info in zin.infolist():
            name = info.filename
            if name.startswith("META-INF/") and (
                name.endswith(".SF") or name.endswith(".RSA") or name.endswith(".DSA")
                or name.endswith(".EC") or name == "META-INF/MANIFEST.MF"
            ):
                continue
            if name in ("classes2.dex", "lib/arm64-v8a/libdrawpile_mcp_arm64-v8a.so"):
                continue
            if name == "classes.dex":
                classes_compress_type = info.compress_type
            elif name == "lib/arm64-v8a/libDrawpile_arm64-v8a.so":
                so_compress_type = info.compress_type

            new_info = zipfile.ZipInfo(filename=name, date_time=info.date_time)
            new_info.compress_type = info.compress_type
            new_info.external_attr = info.external_attr
            new_info.create_system = info.create_system

            if name == "AndroidManifest.xml":
                zout.writestr(new_info, manifest_bytes, compress_type=info.compress_type)
            elif name == "classes.dex":
                zout.writestr(new_info, dex_bytes, compress_type=info.compress_type)
            else:
                zout.writestr(new_info, zin.read(name), compress_type=info.compress_type)

        dex2_info = zipfile.ZipInfo(filename="classes2.dex", date_time=(1981, 1, 1, 1, 1, 0))
        dex2_info.compress_type = classes_compress_type
        zout.writestr(dex2_info, CLASSES2_DEX.read_bytes(), compress_type=classes_compress_type)

        mcp_so_info = zipfile.ZipInfo(
            filename="lib/arm64-v8a/libdrawpile_mcp_arm64-v8a.so",
            date_time=(1981, 1, 1, 1, 1, 0),
        )
        mcp_so_info.compress_type = so_compress_type
        zout.writestr(mcp_so_info, so_bytes, compress_type=so_compress_type)

    print("Running zipalign -p -f 4 ...")
    subprocess.run(["zipalign", "-p", "-f", "4", str(UNSIGNED_APK), str(ALIGNED_APK)], check=True)

    print("Signing APK with apksigner ...")
    SIGNED_DOWNLOAD_APK.parent.mkdir(parents=True, exist_ok=True)
    SIGNED_MOD_APK.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            "apksigner",
            "sign",
            "--ks", str(KEYSTORE),
            "--ks-pass", "pass:android",
            "--key-pass", "pass:android",
            "--out", str(SIGNED_MOD_APK),
            str(ALIGNED_APK),
        ],
        check=True,
    )
    shutil.copy2(SIGNED_MOD_APK, SIGNED_DOWNLOAD_APK)

    print("Verifying signature ...")
    subprocess.run(["apksigner", "verify", "--verbose", str(SIGNED_MOD_APK)], check=True)
    print(f"SUCCESS:\n  {SIGNED_MOD_APK}\n  {SIGNED_DOWNLOAD_APK}")


if __name__ == "__main__":
    main()
