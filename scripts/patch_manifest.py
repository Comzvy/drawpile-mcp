#!/usr/bin/env python3
"""Patch Drawpile's binary AndroidManifest.xml for McpApplication, background_running, and McpForegroundService."""

import os
import struct
import sys
from pathlib import Path

NO_STR = 0xFFFFFFFF


def _encode_utf16_str(s: str) -> bytes:
    raw = s.encode("utf-16le")
    return struct.pack("<H", len(s)) + raw + b"\x00\x00"


def _build_string_pool(strs: list[str]) -> bytes:
    offsets: list[int] = []
    blob = bytearray()
    for s in strs:
        offsets.append(len(blob))
        blob.extend(_encode_utf16_str(s))
    while len(blob) % 4 != 0:
        blob.append(0)
    scount = len(strs)
    hsz = 28
    sstart = hsz + scount * 4
    csz = sstart + len(blob)
    header = struct.pack("<HHI5I", 0x0001, hsz, csz, scount, 0, 0, sstart, 0)
    off_bytes = struct.pack(f"<{scount}I", *offsets)
    return header + off_bytes + bytes(blob)


def _build_res_map(resmap: list[int]) -> bytes:
    hsz = 8
    csz = hsz + len(resmap) * 4
    return struct.pack("<HHI", 0x0180, hsz, csz) + struct.pack(f"<{len(resmap)}I", *resmap)


def _make_start_element(name_idx: int, attrs: list[tuple[int, int, int, int, int]]) -> bytes:
    attr_count = len(attrs)
    csz = 16 + 20 + attr_count * 20
    out = bytearray()
    out.extend(struct.pack("<HHIIII", 0x0102, 16, csz, 0, NO_STR, NO_STR))
    out.extend(struct.pack("<IHHHHHH", name_idx, 20, 20, attr_count, 0, 0, 0))
    for ns_idx, aname_idx, raw_idx, dtype, data_val in attrs:
        out.extend(struct.pack("<IIIHBBI", ns_idx, aname_idx, raw_idx, 8, 0, dtype, data_val))
    return bytes(out)


def _make_end_element(name_idx: int) -> bytes:
    return struct.pack("<HHIIII", 0x0103, 16, 24, 0, NO_STR, NO_STR) + struct.pack("<I", name_idx)


def _shift_idx(val: int, threshold: int) -> int:
    if val != NO_STR and val >= threshold:
        return val + 1
    return val


def parse_and_patch_manifest(src_path: Path, dst_path: Path) -> None:
    data = bytearray(src_path.read_bytes())
    if len(data) < 8 or struct.unpack_from("<H", data, 0)[0] != 0x0003:
        raise ValueError("Not a valid binary AndroidManifest.xml (AXML)")

    pos = 8
    sp_pos = sp_csz = 0
    rm_pos = rm_csz = 0
    strs: list[str] = []
    resmap: list[int] = []

    while pos < len(data):
        ctype, hsz, csz = struct.unpack_from("<HHI", data, pos)
        if ctype == 0x0001:  # RES_STRING_POOL_TYPE
            sp_pos, sp_csz = pos, csz
            scount, _stcount, flags, sstart, _ststart = struct.unpack_from("<5I", data, pos + 8)
            is_utf8 = bool(flags & (1 << 8))
            for i in range(scount):
                (soff,) = struct.unpack_from("<I", data, pos + 28 + i * 4)
                p = pos + sstart + soff
                if is_utf8:
                    p += 2 if (data[p] & 0x80) else 1
                    p += 2 if (data[p] & 0x80) else 1
                    end = data.find(b"\x00", p)
                    strs.append(data[p:end].decode("utf-8", "replace"))
                else:
                    slen = struct.unpack_from("<H", data, p)[0]
                    strs.append(data[p + 2 : p + 2 + slen * 2].decode("utf-16le", "replace"))
        elif ctype == 0x0180:  # RES_XML_RESOURCE_MAP_TYPE
            rm_pos, rm_csz = pos, csz
            rcnt = (csz - hsz) // 4
            resmap = list(struct.unpack_from(f"<{rcnt}I", data, pos + hsz))
            break
        pos += csz

    if sp_csz == 0 or rm_csz == 0:
        raise RuntimeError("Missing StringPool or ResMap in AndroidManifest.xml")

    # Insert foregroundServiceType (0x01010599) at index len(resmap) == 32 if not present
    if 0x01010599 in resmap:
        fgs_type_attr_idx = resmap.index(0x01010599)
    else:
        insert_idx = len(resmap)
        strs.insert(insert_idx, "foregroundServiceType")
        resmap.append(0x01010599)
        fgs_type_attr_idx = insert_idx

        # Shift all existing string indices >= insert_idx in XML chunks
        p = rm_pos + rm_csz
        while p < len(data):
            ctype, hsz, csz = struct.unpack_from("<HHI", data, p)
            if ctype in (0x0100, 0x0101):  # START/END_NAMESPACE
                for off in (12, 16, 20):
                    v = struct.unpack_from("<I", data, p + off)[0]
                    struct.pack_into("<I", data, p + off, _shift_idx(v, insert_idx))
            elif ctype == 0x0102:  # START_ELEMENT
                for off in (12, 16, 20):
                    v = struct.unpack_from("<I", data, p + off)[0]
                    struct.pack_into("<I", data, p + off, _shift_idx(v, insert_idx))
                attr_start, attr_size, attr_count = struct.unpack_from("<HHH", data, p + 24)
                abase = p + 16 + attr_start
                for i in range(attr_count):
                    aoff = abase + i * attr_size
                    for off in (0, 4, 8):
                        v = struct.unpack_from("<I", data, aoff + off)[0]
                        struct.pack_into("<I", data, aoff + off, _shift_idx(v, insert_idx))
                    dtype = data[aoff + 15]
                    if dtype == 3:  # TYPE_STRING
                        dval = struct.unpack_from("<I", data, aoff + 16)[0]
                        struct.pack_into("<I", data, aoff + 16, _shift_idx(dval, insert_idx))
            elif ctype == 0x0103:  # END_ELEMENT
                for off in (12, 16, 20):
                    v = struct.unpack_from("<I", data, p + off)[0]
                    struct.pack_into("<I", data, p + off, _shift_idx(v, insert_idx))
            elif ctype == 0x0104:  # CDATA
                for off in (12, 16):
                    v = struct.unpack_from("<I", data, p + off)[0]
                    struct.pack_into("<I", data, p + off, _shift_idx(v, insert_idx))
                dtype = data[p + 23]
                if dtype == 3:
                    dval = struct.unpack_from("<I", data, p + 24)[0]
                    struct.pack_into("<I", data, p + 24, _shift_idx(dval, insert_idx))
            p += csz

    def ensure_str(val: str) -> int:
        if val in strs:
            return strs.index(val)
        strs.append(val)
        return len(strs) - 1

    android_ns_idx = ensure_str("http://schemas.android.com/apk/res/android")
    uses_perm_idx = ensure_str("uses-permission")
    service_idx = ensure_str("service")
    property_idx = ensure_str("property")

    # ResMap attribute indices
    name_attr_idx = resmap.index(0x01010003)
    exported_attr_idx = resmap.index(0x01010010)
    value_attr_idx = resmap.index(0x01010024)

    # New strings
    mcp_app_name_idx = ensure_str("net.drawpile.android.McpApplication")
    mcp_service_name_idx = ensure_str("net.drawpile.android.McpForegroundService")
    perm_fgs_idx = ensure_str("android.permission.FOREGROUND_SERVICE")
    perm_fgs_special_idx = ensure_str("android.permission.FOREGROUND_SERVICE_SPECIAL_USE")
    perm_post_notif_idx = ensure_str("android.permission.POST_NOTIFICATIONS")
    perm_ignore_batt_idx = ensure_str("android.permission.REQUEST_IGNORE_BATTERY_OPTIMIZATIONS")
    prop_subtype_name_idx = ensure_str("android.app.PROPERTY_SPECIAL_USE_FGS_SUBTYPE")
    prop_subtype_val_idx = ensure_str("Local Drawpile MCP TCP bridge for Antigravity")

    patches_applied: list[str] = []
    insert_perm_pos = None
    insert_service_pos = None
    in_first_uses_perm = False
    has_mcp_service = False

    pos = rm_pos + rm_csz
    while pos < len(data):
        ctype, hsz, csz = struct.unpack_from("<HHI", data, pos)
        if ctype == 0x0102:  # START_ELEMENT
            _line, _comment, _ns, name, attr_start, attr_size, attr_count = struct.unpack_from(
                "<IIIIHHH", data, pos + 8
            )
            el_name = strs[name]
            abase = pos + 16 + attr_start

            if el_name == "application":
                for i in range(attr_count):
                    aoff = abase + i * attr_size
                    _ans, aname, _araw, _tsize, _tres0, ttype, _tdata = struct.unpack_from("<IIIHBBI", data, aoff)
                    if strs[aname] == "name" and ttype == 3:
                        struct.pack_into("<I", data, aoff + 8, mcp_app_name_idx)
                        struct.pack_into("<I", data, aoff + 16, mcp_app_name_idx)
                        patches_applied.append("application.name -> net.drawpile.android.McpApplication")

            elif el_name == "meta-data":
                meta_name = None
                value_aoff = None
                value_type = None
                value_data = None
                for i in range(attr_count):
                    aoff = abase + i * attr_size
                    _ans, aname, araw, _tsize, _tres0, ttype, tdata = struct.unpack_from("<IIIHBBI", data, aoff)
                    aname_s = strs[aname]
                    if aname_s == "name":
                        meta_name = strs[araw] if araw != NO_STR else (strs[tdata] if ttype == 3 else None)
                    elif aname_s == "value":
                        value_aoff = aoff
                        value_type = ttype
                        value_data = tdata
                if meta_name == "android.app.background_running" and value_aoff is not None and value_type == 18:
                    struct.pack_into("<I", data, value_aoff + 16, 0xFFFFFFFF)
                    patches_applied.append(
                        f"meta-data[android.app.background_running].value: {hex(value_data)} -> 0xffffffff"
                    )

            elif el_name == "uses-permission" and insert_perm_pos is None:
                in_first_uses_perm = True

            elif el_name == "service":
                for i in range(attr_count):
                    aoff = abase + i * attr_size
                    _ans, aname, araw, _tsize, _tres0, ttype, tdata = struct.unpack_from("<IIIHBBI", data, aoff)
                    if strs[aname] == "name":
                        sname = strs[araw] if araw != NO_STR else (strs[tdata] if ttype == 3 else None)
                        if sname == "net.drawpile.android.McpForegroundService":
                            has_mcp_service = True

        elif ctype == 0x0103:  # END_ELEMENT
            (_line, _comment, _ns, name) = struct.unpack_from("<IIII", data, pos + 8)
            el_name = strs[name]
            if el_name == "uses-permission" and in_first_uses_perm:
                insert_perm_pos = pos + csz
                in_first_uses_perm = False
            elif el_name == "application":
                insert_service_pos = pos

        pos += csz

    if len(patches_applied) != 2:
        raise RuntimeError(f"Expected 2 in-place patches, got {len(patches_applied)}: {patches_applied}")
    if insert_perm_pos is None or insert_service_pos is None:
        raise RuntimeError(f"Missing insertion points: perm={insert_perm_pos}, svc={insert_service_pos}")

    if not has_mcp_service:
        perm_chunks = b"".join(
            _make_start_element(uses_perm_idx, [(android_ns_idx, name_attr_idx, p_idx, 3, p_idx)])
            + _make_end_element(uses_perm_idx)
            for p_idx in (perm_fgs_idx, perm_fgs_special_idx, perm_post_notif_idx, perm_ignore_batt_idx)
        )
        # Attributes sorted by Android resource ID: name(0x01010003), exported(0x01010010), foregroundServiceType(0x01010599)
        service_chunks = (
            _make_start_element(
                service_idx,
                [
                    (android_ns_idx, name_attr_idx, mcp_service_name_idx, 3, mcp_service_name_idx),
                    (android_ns_idx, exported_attr_idx, NO_STR, 0x12, 0x0),
                    (android_ns_idx, fgs_type_attr_idx, NO_STR, 0x11, 0x40000000),
                ],
            )
            + _make_start_element(
                property_idx,
                [
                    (android_ns_idx, name_attr_idx, prop_subtype_name_idx, 3, prop_subtype_name_idx),
                    (android_ns_idx, value_attr_idx, prop_subtype_val_idx, 3, prop_subtype_val_idx),
                ],
            )
            + _make_end_element(property_idx)
            + _make_end_element(service_idx)
        )
        # Insert back-to-front so earlier offsets remain valid
        data[insert_service_pos:insert_service_pos] = service_chunks
        data[insert_perm_pos:insert_perm_pos] = perm_chunks
        patches_applied.append("uses-permission: FOREGROUND_SERVICE + FOREGROUND_SERVICE_SPECIAL_USE + POST_NOTIFICATIONS + REQUEST_IGNORE_BATTERY_OPTIMIZATIONS")
        patches_applied.append("service: net.drawpile.android.McpForegroundService (exported=false, foregroundServiceType=0x40000000)")

    # Rebuild ResMap & StringPool back-to-front
    new_rm = _build_res_map(resmap)
    data[rm_pos : rm_pos + rm_csz] = new_rm
    new_sp = _build_string_pool(strs)
    data[sp_pos : sp_pos + sp_csz] = new_sp
    struct.pack_into("<I", data, 4, len(data))

    dst_path.write_bytes(bytes(data))
    for p in patches_applied:
        print("PATCHED:", p)


if __name__ == "__main__":
    inspect_dir = Path(os.environ.get("HOME", "/data/user/0/com.agy/files")) / "tmp" / "drawpile_inspect"
    src = Path(sys.argv[1]) if len(sys.argv) > 1 else inspect_dir / "AndroidManifest.xml"
    dst = Path(sys.argv[2]) if len(sys.argv) > 2 else inspect_dir / "AndroidManifest.patched.xml"
    parse_and_patch_manifest(src, dst)
