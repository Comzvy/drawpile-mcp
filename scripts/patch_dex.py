#!/usr/bin/env python3
"""Surgically patch Drawpile's classes.dex so QtNative does not drop/stall C++ runnables
when MainActivity is paused in the background or behind the Android lockscreen."""

import hashlib
import os
import sys
import zlib
from pathlib import Path

PATCHES = [
    (
        "QtNative.runAction() bypass m_activityPaused",
        bytes.fromhex("70205501120063033a0239030f006203380238030b00"),
        bytes.fromhex("70205501120000000000000000006203380238030b00"),
    ),
    (
        "QtNative.runPendingCppRunnablesOnAndroidThread() bypass m_activityPaused",
        bytes.fromhex("620138023801120063023a0239020800620252026e205a002100"),
        bytes.fromhex("62013802380112000000000000000000620252026e205a002100"),
    ),
]


def patch_dex(src_path: Path, dst_path: Path) -> None:
    data = bytearray(src_path.read_bytes())
    for label, old_seq, new_seq in PATCHES:
        count = data.count(old_seq)
        if count != 1:
            raise RuntimeError(f"Expected exactly 1 match for {label} in {src_path}, found {count}")
        off = data.index(old_seq)
        data[off : off + len(old_seq)] = new_seq
        print(f"DEX patch OK: {label} at offset 0x{off:x}")

    sha1 = hashlib.sha1(data[32:]).digest()
    data[12:32] = sha1
    adler = zlib.adler32(data[12:]) & 0xFFFFFFFF
    data[8:12] = adler.to_bytes(4, "little")

    dst_path.write_bytes(bytes(data))
    print(f"DEX patch complete: adler32=0x{adler:08x}")


if __name__ == "__main__":
    inspect_dir = Path(os.environ.get("HOME", "/data/user/0/com.agy/files")) / "tmp" / "drawpile_inspect"
    src = Path(sys.argv[1]) if len(sys.argv) > 1 else inspect_dir / "classes.dex"
    dst = Path(sys.argv[2]) if len(sys.argv) > 2 else inspect_dir / "classes.patched.dex"
    patch_dex(src, dst)
