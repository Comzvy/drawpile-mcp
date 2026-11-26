#!/usr/bin/env python3
"""One-command end-to-end builder for Drawpile 2.3.1 MCP Mod APK (No Shizuku)."""

import os
import shutil
import subprocess
import zipfile
from pathlib import Path

ROOT = Path("/storage/emulated/0/Documents/Mod/drawpile-mcp")
SRC_APK = Path("/storage/emulated/0/Download/1DMP/Programs/Drawpile-2.3.1-30-36-arm64-v8a.apk")
INSPECT_DIR = Path(os.environ.get("HOME", "/data/user/0/com.agy/files")) / "tmp" / "drawpile_inspect"
LIBDIR = INSPECT_DIR / "lib" / "arm64-v8a"
ANDROID_JAR = Path("/data/user/0/com.agy/files/.android-sdk/platforms/android-35/android.jar")


def run(cmd: list[str], desc: str) -> None:
    print(f"=== {desc} ===")
    subprocess.run(cmd, check=True)


def ensure_extracted() -> None:
    if (INSPECT_DIR / "AndroidManifest.xml").exists() and (INSPECT_DIR / "classes.dex").exists() and (LIBDIR / "libDrawpile_arm64-v8a.so").exists():
        return
    INSPECT_DIR.mkdir(parents=True, exist_ok=True)
    print(f"Extracting {SRC_APK.name} -> {INSPECT_DIR} ...")
    with zipfile.ZipFile(SRC_APK, "r") as z:
        z.extractall(INSPECT_DIR)


def verify_symbols(so_path: Path) -> None:
    print("=== Verifying 0 unresolved Qt/Drawpile symbols ===")
    out = subprocess.check_output(["nm", "-u", str(so_path)], text=True)
    undef = {line.strip().split()[-1] for line in out.splitlines() if line.strip()}
    defined: set[str] = set()
    for lib in LIBDIR.glob("*.so"):
        try:
            nout = subprocess.check_output(["nm", "-D", "--defined-only", str(lib)], text=True)
            for l in nout.splitlines():
                parts = l.strip().split()
                if parts:
                    defined.add(parts[-1])
        except Exception:
            pass
    prefixes = ("_ZN", "_ZNK", "_ZTV", "_ZTI", "_ZTS", "_Z23qt_qFindChildren", "DP_")
    missing = [s for s in sorted(undef) if s.startswith(prefixes) and s not in defined]
    if missing:
        raise RuntimeError(f"Unresolved Qt/Drawpile symbols ({len(missing)}): {missing[:15]}")
    print(f"Symbol check OK: 0 unresolved Qt/Drawpile symbols ({len(undef)} total externs)")


def main() -> None:
    ensure_extracted()

    # 1. Patch AndroidManifest.xml and verify with aapt
    run(["python3", str(ROOT / "scripts/patch_manifest.py")], "Patching AndroidManifest.xml")
    tz = INSPECT_DIR / "manifest_check.zip"
    with zipfile.ZipFile(tz, "w") as z:
        z.write(INSPECT_DIR / "AndroidManifest.patched.xml", "AndroidManifest.xml")
    xml_out = subprocess.check_output(["aapt", "dump", "xmltree", str(tz), "AndroidManifest.xml"], text=True)
    for req in (
        "net.drawpile.android.McpApplication",
        "FOREGROUND_SERVICE_SPECIAL_USE",
        "POST_NOTIFICATIONS",
        "REQUEST_IGNORE_BATTERY_OPTIMIZATIONS",
        "McpForegroundService",
        "0x01010599",
        "0x40000000",
        "PROPERTY_SPECIAL_USE_FGS_SUBTYPE",
    ):
        if req not in xml_out:
            raise RuntimeError(f"Manifest check failed: missing {req}")
    print("Manifest XMLTree check OK")

    # 2. Patch classes.dex
    run(["python3", str(ROOT / "scripts/patch_dex.py")], "Patching classes.dex")

    # 3. Compile McpApplication.java + McpForegroundService.java -> classes2.dex
    fgs_classes = INSPECT_DIR / "fgs_classes"
    fgs_dex = INSPECT_DIR / "fgs_dex"
    shutil.rmtree(fgs_classes, ignore_errors=True)
    shutil.rmtree(fgs_dex, ignore_errors=True)
    fgs_classes.mkdir(parents=True, exist_ok=True)
    fgs_dex.mkdir(parents=True, exist_ok=True)
    run(
        [
            "javac", "--release", "8", "-cp", str(ANDROID_JAR),
            "-sourcepath", f"{ROOT / 'android'}:{ROOT / 'android_stub'}",
            "-d", str(fgs_classes),
            str(ROOT / "android_stub/org/qtproject/qt5/android/bindings/QtApplication.java"),
            str(ROOT / "android/net/drawpile/android/McpApplication.java"),
            str(ROOT / "android/net/drawpile/android/McpForegroundService.java"),
        ],
        "Compiling Java McpApplication & McpForegroundService",
    )
    # Remove compile-only QtApplication stub before dexing
    shutil.rmtree(fgs_classes / "org", ignore_errors=True)
    class_files = sorted(str(p) for p in fgs_classes.rglob("*.class"))
    print(f"Dexing {len(class_files)} class file(s): {[Path(p).name for p in class_files]}")
    run(
        [
            "d8", "--min-api", "30", "--lib", str(ANDROID_JAR), "--output", str(fgs_dex),
            *class_files,
        ],
        "Dexing classes2.dex",
    )
    (fgs_dex / "classes.dex").replace(INSPECT_DIR / "classes2.dex")

    # 4. Compile native C++ bridge
    so_out = INSPECT_DIR / "libdrawpile_mcp_arm64-v8a.so"
    run(
        [
            "clang++", "-shared", "-fPIC", "-O2", "-std=c++17", "-march=armv8-a",
            "-Wl,-soname,libdrawpile_mcp_arm64-v8a.so",
            "-Wl,--allow-shlib-undefined",
            str(ROOT / "native/drawpile_mcp_bridge.cpp"),
            "-L", str(LIBDIR),
            "-l:libDrawpile_arm64-v8a.so",
            "-l:libQt5Widgets_arm64-v8a.so",
            "-l:libQt5Svg_arm64-v8a.so",
            "-l:libQt5Gui_arm64-v8a.so",
            "-l:libQt5Core_arm64-v8a.so",
            "-l:libc++_shared.so",
            "-llog", "-pthread",
            "-o", str(so_out),
        ],
        "Compiling drawpile_mcp_bridge.cpp",
    )
    verify_symbols(so_out)

    # 5. Repackage, zipalign, and sign APK
    run(["python3", str(ROOT / "scripts/build_apk.py")], "Repackaging & signing APK")


if __name__ == "__main__":
    main()
