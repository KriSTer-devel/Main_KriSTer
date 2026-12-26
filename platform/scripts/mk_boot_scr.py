#!/usr/bin/env python3
"""Generate and verify U-Boot legacy script image (boot.scr / boot.scr.uimg) without mkimage."""
import struct, sys, time, zlib

IH_MAGIC = 0x27051956
IH_OS_LINUX = 5
IH_ARCH_ARM64 = 22
IH_TYPE_SCRIPT = 6
IH_COMP_NONE = 0

def verify_image(path: str):
    raw = open(path, "rb").read()
    magic, hcrc, ts, size, load, ep, dcrc, os_t, arch, itype, comp = struct.unpack(">IIIIIIIBBBB", raw[:32])
    name = raw[32:64].split(b"\x00", 1)[0].decode("ascii", "replace")
    payload = raw[64:]
    calc_dcrc = zlib.crc32(payload) & 0xFFFFFFFF
    calc_hcrc = zlib.crc32(raw[:4] + b"\x00\x00\x00\x00" + raw[8:64]) & 0xFFFFFFFF
    slen, szero = struct.unpack(">II", payload[:8])
    text = payload[8:8+slen].decode("utf-8")
    assert magic == IH_MAGIC, f"bad magic 0x{magic:08x}"
    assert size == len(payload), f"size mismatch {size} != {len(payload)}"
    assert dcrc == calc_dcrc, f"dcrc mismatch 0x{dcrc:08x} != 0x{calc_dcrc:08x}"
    assert hcrc == calc_hcrc, f"hcrc mismatch 0x{hcrc:08x} != 0x{calc_hcrc:08x}"
    assert szero == 0, f"expected 0 terminator in script header, got {szero}"
    return dict(os=os_t, arch=arch, itype=itype, comp=comp, name=name, text=text)

def build_script_image(text: str, out_path: str, name: str = "KriSTer KV260 boot", os_t=IH_OS_LINUX, arch=IH_ARCH_ARM64):
    body = text.encode("utf-8")
    payload = struct.pack(">II", len(body), 0) + body
    dcrc = zlib.crc32(payload) & 0xFFFFFFFF
    ts = int(time.time())
    name_bytes = name.encode("ascii")[:32].ljust(32, b"\x00")
    hdr_zero = struct.pack(">IIIIIIIBBBB", IH_MAGIC, 0, ts, len(payload), 0, 0, dcrc, os_t, arch, IH_TYPE_SCRIPT, IH_COMP_NONE) + name_bytes
    hcrc = zlib.crc32(hdr_zero) & 0xFFFFFFFF
    hdr = struct.pack(">IIIIIIIBBBB", IH_MAGIC, hcrc, ts, len(payload), 0, 0, dcrc, os_t, arch, IH_TYPE_SCRIPT, IH_COMP_NONE) + name_bytes
    with open(out_path, "wb") as f:
        f.write(hdr + payload)

if __name__ == "__main__":
    orig = verify_image(sys.argv[1])
    print("ORIG VERIFIED:", {k: v for k, v in orig.items() if k != "text"})
    new_text = orig["text"].replace("rw rootwait", "ro rootwait").replace("cma=800M", "cma=256M")
    assert "ro rootwait" in new_text, "failed to set ro rootwait"
    assert "cma=256M" in new_text, "failed to set cma=256M"
    open(sys.argv[2], "w").write(new_text)
    build_script_image(new_text, sys.argv[3], name=orig["name"], os_t=orig["os"], arch=orig["arch"])
    build_script_image(new_text, sys.argv[4], name=orig["name"], os_t=orig["os"], arch=orig["arch"])
    chk = verify_image(sys.argv[3])
    assert chk["text"] == new_text
    print("NEW BOOT.SCR VERIFIED OK! len:", len(new_text))
    for line in new_text.splitlines():
        if "bootargs" in line:
            print("  bootargs:", line)
