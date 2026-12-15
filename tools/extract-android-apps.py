#!/usr/bin/env python3
"""Adds AOSP system apps (Launcher3, Settings, Gallery, ...) from an Android 11 arm64
system image to an android-rootfs made by extract-android-rootfs.py.

    python tools/extract-android-apps.py <image.zip|system.img> <tmp_dir> <android-rootfs> [--list]

--list only prints the app directories in the image (with sizes) and the SHA-1 of its
framework.jar next to the rootfs one, so you can check both come from the same build.
Symlinks found in the extracted trees are merged into <rootfs>/.wkernel-symlinks.tsv.
"""

import hashlib
import importlib.util
import os
import shutil
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("xroot", os.path.join(HERE, "extract-android-rootfs.py"))
xroot = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(xroot)

import ext4  # noqa: E402  (same dependency as extract-android-rootfs.py)

# What to bring over, per partition: (partition, guest mount point, paths under it).
# Android 11 emulator images keep system/system_ext/product as logical partitions inside
# one dynamic-partition "super" (system.img is a GPT disk holding vbmeta + super).
WANT = [
    ("system", "/", [
        "/system/priv-app/SettingsProvider",
        "/system/priv-app/DocumentsUI",
        "/system/priv-app/PackageInstaller",
        "/system/priv-app/ExternalStorageProvider",
        "/system/priv-app/MediaProviderLegacy",
    ]),
    ("system_ext", "/system_ext", [
        "/system_ext/priv-app/Launcher3QuickStep",
        "/system_ext/priv-app/Settings",
        "/system_ext/priv-app/StorageManager",
        "/system_ext/etc",
        "/system_ext/framework",
    ]),
    ("product", "/product", [
        "/product/app/Gallery2",
        "/product/app/DeskClock",
        "/product/app/Calendar",
        "/product/priv-app/SettingsIntelligence",
        "/product/etc",
        "/product/lib64",
    ]),
]
APPS = [p for _, _, ps in WANT for p in ps]  # for --list
# APEXes (MediaProvider lives in one on Android 11).
APEXES = ("com.android.mediaprovider",)


def sha1(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def get_system_img(src, tmp):
    if not src.lower().endswith(".zip"):
        return src
    with zipfile.ZipFile(src) as zf:
        names = [n for n in zf.namelist() if n.endswith("/system.img") or n == "system.img"]
        if not names:
            raise RuntimeError(f"system.img not found in {src}")
        out = os.path.join(tmp, "system.img")
        if not os.path.exists(out):
            print(f"Unpacking {names[0]} ...")
            with zf.open(names[0]) as a, open(out, "wb") as b:
                shutil.copyfileobj(a, b, 1 << 20)
        return out


def lp_partitions(img_path):
    """{name: absolute byte offset} of the logical partitions in a GPT disk's 'super'."""
    import struct
    with open(img_path, "rb") as f:
        f.seek(512)
        hdr = f.read(92)
        if hdr[:8] != b"EFI PART":
            return {}
        lba, num, sz = struct.unpack_from("<QII", hdr, 72)
        super_off = None
        f.seek(lba * 512)
        for _ in range(num):
            e = f.read(sz)
            if e[56:128].decode("utf-16le").rstrip("\0") == "super":
                super_off = struct.unpack_from("<Q", e, 32)[0] * 512
        if super_off is None:
            return {}
        f.seek(super_off + 3 * 4096)  # reserved + primary/backup geometry
        h = f.read(256)
        if struct.unpack_from("<I", h)[0] != 0x414C5030:
            return {}
        hsz = struct.unpack_from("<I", h, 8)[0]
        tables_size = struct.unpack_from("<I", h, 44)[0]
        (po, pn, ps), (eo, en, es) = struct.unpack_from("<III", h, 80), struct.unpack_from("<III", h, 92)
        f.seek(super_off + 3 * 4096 + hsz)
        t = f.read(tables_size)
        exts = [struct.unpack_from("<QIQI", t, eo + i * es) for i in range(en)]
        out = {}
        for i in range(pn):
            e = t[po + i * ps:po + (i + 1) * ps]
            name = e[:36].rstrip(b"\0").decode()
            first, count = struct.unpack_from("<II", e, 40)
            if count == 1:  # multi-extent partitions are not needed here
                out[name] = super_off + exts[first][2] * 512
        return out


def open_volume(raw_path, offset=None):
    f = open(raw_path, "rb")
    off = xroot.find_ext4_offset(f) if offset is None else offset
    return f, ext4.Volume(xroot.OffsetStream(f, off), ignore_flags=True, ignore_checksum=True)


def lookup(vol, guest):
    node = vol.root
    for part in [p for p in guest.split("/") if p]:
        if not isinstance(node, ext4.Directory):
            return None
        try:
            node = node.inode_at(part)
        except FileNotFoundError:
            return None
        if node is None:
            return None
    return node


def children(node):
    for entry, ft in node.opendir():
        name = entry.name_str if hasattr(entry, "name_str") else str(entry)
        if name not in (".", ".."):
            yield name


def tree_size(node):
    if isinstance(node, ext4.Directory):
        return sum(tree_size(node.inode_at(n)) for n in children(node))
    if isinstance(node, ext4.File):
        return node.i_size
    return 0


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        sys.exit(2)
    src, tmp, root = sys.argv[1], sys.argv[2], sys.argv[3]
    list_only = "--list" in sys.argv[4:]
    os.makedirs(tmp, exist_ok=True)
    raw = xroot.maybe_unsparse(get_system_img(src, tmp), os.path.join(tmp, "system.raw.img"))

    parts = lp_partitions(raw)
    plan = []  # (partition offset or None, mount point, present paths)
    fw_vol = None
    handles = []
    for part, mount, paths in WANT:
        off = parts.get(part) if parts else None
        if parts and off is None:
            print(f"partition {part} not found")
            continue
        f, vol = open_volume(raw, off)
        handles.append(f)
        present = []
        for g in paths:
            node = lookup(vol, g[len(mount.rstrip("/")):] or "/")
            if node is not None:
                present.append(g)
                print(f"  [{part}] {g}  {tree_size(node) / 1048576:.1f} MiB")
        if part == "system":
            fw_vol = vol
            apexes = lookup(vol, "/system/apex")
            if apexes is not None:
                for n in children(apexes):
                    if any(n.startswith(w) for w in APEXES):
                        present.append(f"/system/apex/{n}")
                        print(f"  [system] /system/apex/{n}")
        plan.append((off, mount, present))
    fw = lookup(fw_vol, "/system/framework/framework.jar") if fw_vol is not None else None
    if fw is not None:
        tmp_fw = os.path.join(tmp, "framework.jar")
        src_fw = fw.open()
        with open(tmp_fw, "wb") as out:
            shutil.copyfileobj(src_fw, out, 1 << 20)
        ours = os.path.join(root, "system", "framework", "framework.jar")
        a, b = sha1(tmp_fw), (sha1(ours) if os.path.exists(ours) else "missing")
        print(f"framework.jar image {a}\nframework.jar rootfs {b}\n{'SAME BUILD' if a == b else 'DIFFERENT BUILD'}")
    for f in handles:
        f.close()
    if list_only:
        return

    symlinks = {}
    real_find = xroot.find_ext4_offset
    for off, mount, present in plan:
        if not present:
            continue
        print(f"Extracting {mount} ...")
        if off is not None:
            xroot.find_ext4_offset = lambda _f, _o=off: _o
        try:
            xroot.extract_ext4_tree(raw, root, mount, symlinks, keep_prefixes=present)
        finally:
            xroot.find_ext4_offset = real_find
    # As on the device: /system/product -> /product, /system/system_ext -> /system_ext.
    symlinks.setdefault("/system/product", "/product")
    symlinks.setdefault("/system/system_ext", "/system_ext")

    # MediaProvider APEX -> /apex/<name>
    apex_dir = os.path.join(root, "system", "apex")
    if os.path.isdir(apex_dir):
        for fname in sorted(os.listdir(apex_dir)):
            fpath = os.path.join(apex_dir, fname)
            if not (fname.endswith(".apex") and os.path.isfile(fpath)):
                continue
            with zipfile.ZipFile(fpath) as azf:
                cname = xroot.canonical_apex_name(fname, azf)
                if any(cname.startswith(w) for w in APEXES) and "apex_payload.img" in azf.namelist():
                    payload = os.path.join(tmp, f"{cname}.img")
                    with azf.open("apex_payload.img") as a, open(payload, "wb") as b:
                        shutil.copyfileobj(a, b)
                    print(f"Extracting APEX {fname} -> /apex/{cname}")
                    xroot.extract_ext4_tree(payload, root, f"/apex/{cname}", symlinks)
                    os.remove(payload)
            os.remove(fpath)  # like extract-android-rootfs.py: keep only the payload

    tsv = os.path.join(root, ".wkernel-symlinks.tsv")
    old = {}
    if os.path.exists(tsv):
        with open(tsv, encoding="utf-8") as fh:
            for line in fh:
                k, _, v = line.rstrip("\n").partition("\t")
                if k:
                    old[k] = v
    old.update(symlinks)
    with open(tsv, "w", encoding="utf-8", newline="\n") as fh:
        for k in sorted(old):
            fh.write(f"{k}\t{old[k]}\n")
    print(f"Done: {len(present)} app trees, {len(symlinks)} new symlinks")


if __name__ == "__main__":
    main()
