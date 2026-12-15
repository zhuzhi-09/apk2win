#!/usr/bin/env python3
"""Extracts an AOSP Android 11 arm64 system.img and its APEX payloads into android-rootfs/."""

import io
import json
import os
import re
import shutil
import struct
import sys
import zipfile

import ext4

SPARSE_MAGIC = 0xED26FF3A
EXT4_SUPER_MAGIC = 0xEF53
EXT4_SB_OFF = 0x400


class OffsetStream:
    """Seekable read-only file slice starting at `base_offset`."""

    def __init__(self, f, base_offset: int):
        self.f = f
        self.base = base_offset

    def read(self, n: int = -1) -> bytes:
        return self.f.read(n)

    def peek(self, n: int = 0) -> bytes:
        pos = self.f.tell()
        data = self.f.read(n if n > 0 else 4096)
        self.f.seek(pos, os.SEEK_SET)
        return data

    def seek(self, offset: int, whence: int = os.SEEK_SET) -> int:
        if whence == os.SEEK_SET:
            return self.f.seek(self.base + offset, os.SEEK_SET) - self.base
        if whence == os.SEEK_CUR:
            return self.f.seek(offset, os.SEEK_CUR) - self.base
        if whence == os.SEEK_END:
            return self.f.seek(offset, os.SEEK_END) - self.base
        raise ValueError(whence)

    def tell(self) -> int:
        return self.f.tell() - self.base


def maybe_unsparse(src_path: str, raw_path: str) -> str:
    with open(src_path, "rb") as f:
        hdr = f.read(28)
        if len(hdr) < 28:
            raise RuntimeError(f"{src_path} too small")
        magic, maj, min_, hdr_sz, chunk_hdr_sz, blk_sz, total_blks, total_chunks, _ = struct.unpack(
            "<IHHHHIIII", hdr
        )
        if magic != SPARSE_MAGIC:
            return src_path

        print(f"Unsparsing {src_path}: {total_blks} blocks x {blk_sz} B ({total_chunks} chunks)...")
        f.seek(hdr_sz)
        with open(raw_path, "wb") as out:
            out.truncate(total_blks * blk_sz)
            cur_blk = 0
            for _ in range(total_chunks):
                chdr = f.read(chunk_hdr_sz)
                ctype, _, chunk_blks, total_sz = struct.unpack("<HHII", chdr[:12])
                data_sz = total_sz - chunk_hdr_sz
                out_off = cur_blk * blk_sz
                if ctype == 0xCAC1:  # RAW
                    out.seek(out_off)
                    rem = data_sz
                    while rem > 0:
                        b = f.read(min(rem, 4 * 1024 * 1024))
                        out.write(b)
                        rem -= len(b)
                elif ctype == 0xCAC2:  # FILL
                    fill = f.read(4)
                    if data_sz > 4:
                        f.read(data_sz - 4)
                    if fill != b"\x00\x00\x00\x00":
                        pat = fill * (blk_sz // 4)
                        out.seek(out_off)
                        for _ in range(chunk_blks):
                            out.write(pat)
                elif ctype == 0xCAC3:  # DONT_CARE
                    if data_sz > 0:
                        f.read(data_sz)
                elif ctype == 0xCAC4:  # CRC32
                    f.read(data_sz)
                cur_blk += chunk_blks
        return raw_path


def is_ext4_at(f, off: int, file_size: int) -> bool:
    if off < 0 or off + EXT4_SB_OFF + 0x3A > file_size:
        return False
    f.seek(off + EXT4_SB_OFF + 0x38)
    return struct.unpack("<H", f.read(2))[0] == EXT4_SUPER_MAGIC


def find_super_system_offset(f, super_off: int, file_size: int):
    # LpMetadataGeometry at super_off + 4096, LpMetadataHeader at super_off + 12288
    geom_off = super_off + 4096
    if geom_off + 52 > file_size:
        return None
    f.seek(geom_off)
    geom = f.read(52)
    geom_magic = struct.unpack("<I", geom[0:4])[0]
    if geom_magic != 0x616C4467:  # 'gDla'
        return None

    hdr_off = super_off + 12288
    if hdr_off + 104 > file_size:
        return None
    f.seek(hdr_off)
    hdr = f.read(104)
    hdr_magic = struct.unpack("<I", hdr[0:4])[0]
    if hdr_magic != 0x414C5030:  # '0PLA'
        return None
    header_size = struct.unpack("<I", hdr[8:12])[0]
    part_off, part_num, part_esz = struct.unpack("<III", hdr[80:92])
    ext_off, ext_num, ext_esz = struct.unpack("<III", hdr[92:104])
    tables_base = hdr_off + header_size

    for i in range(part_num):
        p_pos = tables_base + part_off + i * part_esz
        if p_pos + 52 > file_size:
            break
        f.seek(p_pos)
        pent = f.read(part_esz)
        pname = pent[:36].split(b"\x00", 1)[0].decode("ascii", "ignore")
        first_ext, num_exts = struct.unpack("<II", pent[40:48])
        if pname in ("system", "system_a") and num_exts > 0 and first_ext < ext_num:
            e_pos = tables_base + ext_off + first_ext * ext_esz
            if e_pos + 24 > file_size:
                continue
            f.seek(e_pos)
            ext = f.read(24)
            _num_sectors, target_type, target_data, _target_source = struct.unpack("<QIQI", ext)
            if target_type == 0:  # LP_TARGET_TYPE_LINEAR
                sys_off = super_off + target_data * 512
                if is_ext4_at(f, sys_off, file_size):
                    return sys_off
    return None


def find_ext4_offset(f) -> int:
    f.seek(0, os.SEEK_END)
    file_size = f.tell()

    # 1. Raw ext4 at offset 0
    if is_ext4_at(f, 0, file_size):
        return 0

    # 2. GPT partition table (LBA 1 at 512)
    if file_size >= 1024:
        f.seek(512)
        gpt = f.read(92)
        if len(gpt) == 92 and gpt[:8] == b"EFI PART":
            part_lba = struct.unpack("<Q", gpt[72:80])[0]
            num_parts = struct.unpack("<I", gpt[80:84])[0]
            entry_sz = struct.unpack("<I", gpt[84:88])[0]
            for idx in range(num_parts):
                f.seek(part_lba * 512 + idx * entry_sz)
                ent = f.read(entry_sz)
                if len(ent) < 128 or ent[:16] == b"\x00" * 16:
                    continue
                first_lba, _last_lba = struct.unpack("<QQ", ent[32:48])
                if first_lba == 0 or first_lba * 512 >= file_size:
                    continue
                off = first_lba * 512
                if is_ext4_at(f, off, file_size):
                    return off
                pname = ent[56:128].decode("utf-16-le", "ignore").rstrip("\x00")
                if pname == "super":
                    lp_off = find_super_system_offset(f, off, file_size)
                    if lp_off is not None:
                        return lp_off

    raise RuntimeError("No ext4 filesystem found in image")


def extract_ext4_tree(img_path: str, out_root: str, guest_prefix: str, symlinks: dict, keep_prefixes=None):
    with open(img_path, "rb") as raw_f:
        off = find_ext4_offset(raw_f)
        vol = ext4.Volume(OffsetStream(raw_f, off), ignore_flags=True, ignore_checksum=True)
        seen_dirs = set()

        def walk_dir(d_inode, cur_guest: str):
            for entry, ft in d_inode.opendir():
                name = entry.name_str if hasattr(entry, "name_str") else str(entry)
                if name in (".", ".."):
                    continue
                child_guest = f"{cur_guest.rstrip('/')}/{name}"
                if keep_prefixes is not None and not any(
                    child_guest == p or child_guest.startswith(p + "/") or p.startswith(child_guest + "/")
                    for p in keep_prefixes
                ):
                    continue
                inode = d_inode.inode_at(name)
                if inode is None:
                    continue
                host_dst = os.path.join(out_root, *child_guest.lstrip("/").split("/"))
                if isinstance(inode, ext4.Directory):
                    if child_guest not in seen_dirs:
                        seen_dirs.add(child_guest)
                        os.makedirs(host_dst, exist_ok=True)
                        walk_dir(inode, child_guest)
                elif isinstance(inode, ext4.SymbolicLink):
                    target = inode.readlink()
                    if isinstance(target, (bytes, bytearray)):
                        target = target.decode("utf-8", "replace")
                    symlinks[child_guest] = target
                elif isinstance(inode, ext4.File):
                    if os.path.isfile(host_dst) and os.path.getsize(host_dst) == inode.i_size:
                        continue
                    os.makedirs(os.path.dirname(host_dst), exist_ok=True)
                    src = inode.open()
                    try:
                        with open(host_dst, "wb") as dst:
                            while True:
                                chunk = src.read(1024 * 1024)
                                if not chunk:
                                    break
                                dst.write(chunk)
                    finally:
                        if hasattr(src, "close"):
                            src.close()

        walk_dir(vol.root, guest_prefix)


def canonical_apex_name(apex_filename: str, zf: zipfile.ZipFile) -> str:
    if "apex_manifest.json" in zf.namelist():
        try:
            meta = json.loads(zf.read("apex_manifest.json").decode("utf-8"))
            if meta.get("name"):
                return meta["name"]
        except Exception:
            pass
    if "apex_manifest.pb" in zf.namelist():
        pb = zf.read("apex_manifest.pb")
        m = re.search(rb"(com\.android\.[a-z0-9_.]+)", pb)
        if m:
            return m.group(1).decode("ascii")
    base = apex_filename[:-5] if apex_filename.endswith(".apex") else apex_filename
    for suf in (".release", ".debug", ".bootstrap"):
        if base.endswith(suf):
            base = base[: -len(suf)]
    return base


def main():
    src_path = sys.argv[1]
    tmp_dir = sys.argv[2]
    out_root = sys.argv[3]

    os.makedirs(tmp_dir, exist_ok=True)
    os.makedirs(out_root, exist_ok=True)

    if src_path.lower().endswith(".zip"):
        with zipfile.ZipFile(src_path, "r") as zf:
            sys_members = [n for n in zf.namelist() if n.endswith("/system.img") or n == "system.img"]
            if not sys_members:
                raise RuntimeError(f"system.img not found in {src_path}: {zf.namelist()}")
            sys_img_sparse = os.path.join(tmp_dir, "system.img")
            print(f"Extracting {sys_members[0]} -> {sys_img_sparse}...")
            with zf.open(sys_members[0]) as src, open(sys_img_sparse, "wb") as dst:
                shutil.copyfileobj(src, dst)
    else:
        sys_img_sparse = src_path

    sys_img_raw = maybe_unsparse(sys_img_sparse, os.path.join(tmp_dir, "system.raw.img"))
    symlinks = {}

    keep = [
        "/bin",
        "/etc",
        "/lib",
        "/lib64",
        "/apex",
        "/system/bin",
        "/system/lib64",
        "/system/etc",
        "/system/fonts",
        "/system/framework",
        "/system/apex",
        "/system/usr",
    ]
    print("Extracting system.img ext4 tree...")
    extract_ext4_tree(sys_img_raw, out_root, "/", symlinks, keep_prefixes=keep)

    # Extract APEX payloads into /apex/<name>
    apex_dir = os.path.join(out_root, "system", "apex")
    wanted_apexes = (
        "com.android.art",
        "com.android.runtime",
        "com.android.i18n",
        "com.android.tzdata",
        "com.android.conscrypt",
        "com.android.os.statsd",
        "com.android.resolv",
        "com.android.wifi",  # framework-wifi.jar (WifiManager); on the boot classpath
    )
    if os.path.isdir(apex_dir):
        for fname in sorted(os.listdir(apex_dir)):
            fpath = os.path.join(apex_dir, fname)
            if fname.endswith(".apex") and os.path.isfile(fpath):
                with zipfile.ZipFile(fpath, "r") as azf:
                    cname = canonical_apex_name(fname, azf)
                    extract_ok = (
                        any(cname == w or cname.startswith(w) for w in wanted_apexes)
                        and "apex_payload.img" in azf.namelist()
                    )
                    if extract_ok:
                        payload_path = os.path.join(tmp_dir, f"{cname}.img")
                        with azf.open("apex_payload.img") as src, open(payload_path, "wb") as dst:
                            shutil.copyfileobj(src, dst)
                        print(f"Extracting APEX {fname} -> /apex/{cname}")
                        extract_ext4_tree(payload_path, out_root, f"/apex/{cname}", symlinks)
                        os.remove(payload_path)
                os.remove(fpath)
            elif os.path.isdir(fpath):
                cname = fname
                for suf in (".release", ".debug", ".bootstrap"):
                    if cname.endswith(suf):
                        cname = cname[: -len(suf)]
                if any(cname == w or cname.startswith(w) for w in wanted_apexes):
                    dst_dir = os.path.join(out_root, "apex", cname)
                    if not os.path.exists(dst_dir):
                        os.makedirs(os.path.dirname(dst_dir), exist_ok=True)
                        shutil.move(fpath, dst_dir)
                        print(f"Moved flattened APEX {fname} -> /apex/{cname}")
                    else:
                        shutil.rmtree(fpath)
                else:
                    shutil.rmtree(fpath)

    # Ensure /apex/<base> exists if named com.android.art.release etc.
    apex_out = os.path.join(out_root, "apex")
    if os.path.isdir(apex_out):
        for d in list(os.listdir(apex_out)):
            for w in wanted_apexes:
                if d != w and d.startswith(w + ".") and not os.path.exists(os.path.join(apex_out, w)):
                    symlinks[f"/apex/{w}"] = f"/apex/{d}"

    # Ensure /system/bin/linker64 and /system/bin/dalvikvm64 symlinks exist
    if (
        "/system/bin/linker64" not in symlinks
        and not os.path.exists(os.path.join(out_root, "system", "bin", "linker64"))
        and os.path.exists(os.path.join(out_root, "apex", "com.android.runtime", "bin", "linker64"))
    ):
        symlinks["/system/bin/linker64"] = "/apex/com.android.runtime/bin/linker64"
    if (
        "/system/bin/dalvikvm64" not in symlinks
        and not os.path.exists(os.path.join(out_root, "system", "bin", "dalvikvm64"))
        and os.path.exists(os.path.join(out_root, "apex", "com.android.art", "bin", "dalvikvm64"))
    ):
        symlinks["/system/bin/dalvikvm64"] = "/apex/com.android.art/bin/dalvikvm64"

    # Non-isolated linkerconfig for wkernel (matches Android 11 APEX namespace names).
    # "system" is not exported: libnativeloader links an app's classloader namespace to the
    # exported "system" namespace if there is one, else to "default". The process's libc,
    # liblog, ... are loaded in "default"; linked to "system" (own search paths, nothing
    # loaded, links are not followed transitively) an app native library pulled in a second
    # libc and failed with "TLS symbol ... using IE access model".
    lc_dir = os.path.join(out_root, "linkerconfig")
    os.makedirs(lc_dir, exist_ok=True)
    search_paths = (
        "/apex/com.android.art/${LIB}:/system/${LIB}:"
        "/apex/com.android.conscrypt/${LIB}:"
        "/apex/com.android.os.statsd/${LIB}:/apex/com.android.resolv/${LIB}"
    )
    all_ns = (
        "system,art,conscrypt,neuralnetworks,adbd,"
        "com_android_art,com_android_conscrypt,com_android_i18n,"
        "com_android_os_statsd,com_android_runtime,com_android_resolv,com_android_neuralnetworks"
    )
    ns_blocks = []
    for ns in ["default"] + all_ns.split(","):
        if ns == "default":
            ns_blocks.append(
                f"namespace.default.isolated = false\n"
                f"namespace.default.search.paths = {search_paths}\n"
                f"namespace.default.asan.search.paths = {search_paths}\n"
                f"namespace.default.permitted.paths = /apex:/system:/data\n"
            )
        else:
            ns_blocks.append(
                f"namespace.{ns}.isolated = false\n"
                f"namespace.{ns}.visible = {'false' if ns == 'system' else 'true'}\n"
                f"namespace.{ns}.links = default\n"
                f"namespace.{ns}.link.default.allow_all_shared_libs = true\n"
                f"namespace.{ns}.search.paths = {search_paths}\n"
                f"namespace.{ns}.asan.search.paths = {search_paths}\n"
                f"namespace.{ns}.permitted.paths = /apex:/system:/data\n"
            )
    sections_body = f"additional.namespaces = {all_ns}\n" + "\n".join(ns_blocks)
    ld_cfg = (
        "dir.system = /system/bin/\n"
        "dir.art = /apex/com.android.art/bin/\n"
        "dir.runtime = /apex/com.android.runtime/bin/\n\n"
        f"[system]\n{sections_body}\n"
        f"[art]\n{sections_body}\n"
        f"[runtime]\n{sections_body}\n"
    )
    with open(os.path.join(lc_dir, "ld.config.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write(ld_cfg)

    art_lc = os.path.join(out_root, "apex", "com.android.art", "etc", "ld.config.txt")
    if os.path.isdir(os.path.dirname(art_lc)):
        with open(art_lc, "w", encoding="utf-8", newline="\n") as f:
            f.write(ld_cfg)

    for d in (
        "data/dalvik-cache/arm64",
        "data/local/tmp",
        "tmp",
        "proc",
        "dev",
        "sys",
    ):
        os.makedirs(os.path.join(out_root, *d.split("/")), exist_ok=True)

    tsv = os.path.join(out_root, ".wkernel-symlinks.tsv")
    with open(tsv, "w", encoding="utf-8", newline="\n") as f:
        for k in sorted(symlinks):
            f.write(f"{k}\t{symlinks[k]}\n")

    print(f"Done extracting android-rootfs to {out_root} ({len(symlinks)} symlinks)")


if __name__ == "__main__":
    main()
