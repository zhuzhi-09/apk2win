#!/usr/bin/env python3
"""Extract Android 16 (API 36.1) x86_64 system.img + APEX/CAPEX + Digitalis prebuilts into android-rootfs-x86_64/."""

import argparse
import glob
import gzip
import io
import json
import os
import re
import shutil
import struct
import sys
import zipfile

import a2w_paths
import ext4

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


def is_ext4_at(f, off: int, file_size: int) -> bool:
    if off < 0 or off + EXT4_SB_OFF + 0x3A > file_size:
        return False
    f.seek(off + EXT4_SB_OFF + 0x38)
    return struct.unpack("<H", f.read(2))[0] == EXT4_SUPER_MAGIC


def find_super_partition_offset(f, super_off: int, file_size: int, names=("system", "system_a")):
    geom_off = super_off + 4096
    if geom_off + 52 > file_size:
        return None
    f.seek(geom_off)
    if struct.unpack("<I", f.read(4))[0] != 0x616C4467:  # 'gDla'
        return None

    hdr_off = super_off + 12288
    if hdr_off + 104 > file_size:
        return None
    f.seek(hdr_off)
    hdr = f.read(104)
    if struct.unpack("<I", hdr[0:4])[0] != 0x414C5030:  # '0PLA'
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
        if pname in names and num_exts > 0 and first_ext < ext_num:
            e_pos = tables_base + ext_off + first_ext * ext_esz
            if e_pos + 24 > file_size:
                continue
            f.seek(e_pos)
            _num_sec, target_type, target_data, _src = struct.unpack("<QIQI", f.read(24))
            if target_type == 0:
                part_start = super_off + target_data * 512
                if is_ext4_at(f, part_start, file_size):
                    return part_start
    return None


def find_ext4_offset(f, names=("system", "system_a")) -> int:
    f.seek(0, os.SEEK_END)
    file_size = f.tell()
    if is_ext4_at(f, 0, file_size):
        return 0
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
                first_lba = struct.unpack("<Q", ent[32:40])[0]
                if first_lba == 0 or first_lba * 512 >= file_size:
                    continue
                off = first_lba * 512
                pname = ent[56:128].decode("utf-16-le", "ignore").rstrip("\x00")
                if pname == "super":
                    lp_off = find_super_partition_offset(f, off, file_size, names=names)
                    if lp_off is not None:
                        return lp_off
    raise RuntimeError(f"No ext4 filesystem found for {names}")


def extract_ext4_stream(raw_f, off: int, out_root: str, guest_prefix: str, symlinks: dict, keep_prefixes=None, skip=()):
    vol = ext4.Volume(OffsetStream(raw_f, off), ignore_flags=True, ignore_checksum=True)
    seen_dirs = set()

    def walk_dir(d_inode, cur_guest: str):
        for entry, _ft in d_inode.opendir():
            name = entry.name_str if hasattr(entry, "name_str") else str(entry)
            if name in (".", ".."):
                continue
            child_guest = f"{cur_guest.rstrip('/')}/{name}"
            if any(child_guest == p for p in skip):
                continue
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
                if isinstance(target, bytes):
                    target = target.decode("utf-8", "replace")
                symlinks[child_guest] = target
            elif isinstance(inode, ext4.File):
                os.makedirs(os.path.dirname(host_dst), exist_ok=True)
                with open(host_dst, "wb") as out:
                    out.write(inode.open().read())

    root_inode = vol.root
    if guest_prefix != "/":
        os.makedirs(os.path.join(out_root, *guest_prefix.lstrip("/").split("/")), exist_ok=True)
    walk_dir(root_inode, guest_prefix)


def canonical_apex_name(fname: str, zf: zipfile.ZipFile) -> str:
    if "apex_manifest.pb" in zf.namelist(): # field 1, a string
        b = zf.read("apex_manifest.pb")
        if len(b) > 2 and b[0] == 0x0A and b[1] < 128:
            return b[2 : 2 + b[1]].decode()
    if "apex_manifest.json" in zf.namelist():
        try:
            m = json.loads(zf.read("apex_manifest.json").decode("utf-8", "ignore"))
            if m.get("name"):
                return m["name"]
        except Exception:
            pass
    base = fname
    for suf in (".capex", ".apex", ".release", ".debug", ".bootstrap"):
        if base.endswith(suf):
            base = base[: -len(suf)]
    # The google_apis image ships Google's builds of the modules (com.google.android.art,
    # com.google.android.tzdata6); they mount under the AOSP name, like the AOSP builds.
    if base.startswith("com.google.android."):
        base = "com.android." + base[len("com.google.android."):]
        if re.fullmatch(r"com\.android\.tzdata\d+", base):
            base = "com.android.tzdata"
    return base


def extract_apex_file(fpath: str, fname: str, out_root: str, symlinks: dict) -> None:
    with zipfile.ZipFile(fpath, "r") as zf:
        inner_zf = zf
        inner_buf = None
        if "original_apex" in zf.namelist():
            inner_buf = io.BytesIO(zf.read("original_apex"))
            inner_zf = zipfile.ZipFile(inner_buf, "r")
        try:
            cname = canonical_apex_name(fname, inner_zf)
            if "apex_payload.img" not in inner_zf.namelist():
                return
            payload = inner_zf.read("apex_payload.img")
            print(f"[apex] Extracting {fname} -> /apex/{cname} ({len(payload)/(1024*1024):.1f} MiB)")
            extract_ext4_stream(io.BytesIO(payload), 0, out_root, f"/apex/{cname}", symlinks)
            # The package manager parses the module file itself; apex-service.c names it.
            keep = os.path.join(os.path.dirname(fpath), cname + ".apex")
            if inner_buf:
                with open(keep, "wb") as f:
                    f.write(inner_buf.getvalue())
            elif os.path.abspath(keep) != os.path.abspath(fpath):
                shutil.copyfile(fpath, keep)
        finally:
            if inner_zf is not zf:
                inner_zf.close()


# WebView, which many applications need, and the library with most of it. They are packed; with stubs in
# their places, Android would unpack them to /data at its first start. Here they are unpacked at once.
PACKED_APPS = ("WebViewGoogle", "TrichromeLibrary")


def unpack_apps(out_root: str) -> None:
    for name in PACKED_APPS:
        apk = os.path.join(out_root, "product", "app", name, name + ".apk")
        if os.path.isfile(apk + ".gz"):
            with gzip.open(apk + ".gz", "rb") as src, open(apk, "wb") as dst:
                shutil.copyfileobj(src, dst)
            os.remove(apk + ".gz")
            print(f"[extract] Unpacked {name}.apk")


# Of the other partitions everything but big applications that no part of the system needs.
def other_partitions(raw_f, out_root: str, symlinks: dict) -> None:
    keep_product_apps = {"ModuleMetadataGoogle", "PixelThemesStub", *PACKED_APPS}
    for part in ("system_ext", "product", "vendor"):
        off = find_ext4_offset(raw_f, names=(part, part + "_a"))
        vol = ext4.Volume(OffsetStream(raw_f, off), ignore_flags=True, ignore_checksum=True)
        skip = ["/system_ext/priv-app/GoogleServicesFramework", "/product/etc/permissions/split-permissions-google.xml", "/system_ext/priv-app/GoogleSdkSetup",
                "/system_ext/priv-app/GoogleFeedback", "/system_ext/priv-app/CFSatelliteService"]
        if part == "product":
            for d in ("app", "priv-app"):
                skip += [f"/product/{d}/{e.name_str}" for e, _ in vol.root.inode_at(d).opendir() if e.name_str not in keep_product_apps]
        print(f"[extract] Extracting {part}...")
        extract_ext4_stream(raw_f, off, out_root, "/" + part, symlinks, skip=skip)


# Google's closed-source ARM translator and the arm guest libraries it uses. We only run
# Digitalis, which brings its own complete set, so none of this may stay in the rootfs.
GOOGLE_TRANSLATION_FILES = (
    "system/lib64/libndk_translation*",
    "system/lib64/arm64",
    "system/lib/arm",
    "system/bin/ndk_translation*",
    "system/bin/arm64",
    "system/bin/arm",
    "system/etc/init/ndk_translation*",
    "system/etc/binfmt_misc/arm*",
    "system/etc/ld.config.arm*.txt",
    "system/etc/cpuinfo.arm*.txt",
)
NATIVE_BRIDGE_PROPS = {
    # From vendor_digitalis_prebuilts/digitalis-prebuilts.mk
    "ro.dalvik.vm.native.bridge": "libberberis_arm64.so",
    "ro.dalvik.vm.isa.arm64": "x86_64",
    "ro.enable.native.bridge.exec": "1",
}


def remove_google_translation(out_root: str) -> None:
    count = 0
    for pattern in GOOGLE_TRANSLATION_FILES:
        for path in glob.glob(os.path.join(out_root, *pattern.split("/"))):
            if os.path.isdir(path):
                shutil.rmtree(path)
            else:
                os.remove(path)
            count += 1
    print(f"[bridge] Removed {count} libndk_translation files/directories")


def set_native_bridge_props(out_root: str) -> None:
    """Point build.prop at Digitalis: ro.* properties keep their first value, so replace them."""
    path = os.path.join(out_root, "system", "build.prop")
    drop = re.compile(r"(ro\.dalvik\.vm\.native\.bridge|ro\.dalvik\.vm\.isa\.arm(64)?|ro\.enable\.native\.bridge\.exec|ro\.berberis\.\w+)\??=")
    with open(path, encoding="utf-8", newline="") as f:
        lines = [ln for ln in f.read().splitlines() if not drop.match(ln.lstrip("#")) and "libndk_translation" not in ln]
    lines.append("# ARM64 native bridge: Digitalis (tools/extract-android16-rootfs.py)")
    lines += [f"{k}={v}" for k, v in NATIVE_BRIDGE_PROPS.items()]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")


def overlay_digitalis(digitalis_dir: str, out_root: str) -> None:
    src_sys = os.path.join(digitalis_dir, "system")
    if not os.path.isdir(src_sys):
        raise RuntimeError(f"Digitalis system/ dir not found at {src_sys}")
    count = 0
    for root, _dirs, files in os.walk(src_sys):
        rel_dir = os.path.relpath(root, digitalis_dir)
        dst_dir = os.path.join(out_root, rel_dir)
        os.makedirs(dst_dir, exist_ok=True)
        for fn in files:
            shutil.copy2(os.path.join(root, fn), os.path.join(dst_dir, fn))
            count += 1
    print(f"[digitalis] Overlaid {count} prebuilt artifacts")


# Hardware whose services need the emulator's host. Android learns from these files what a device
# has, and waits forever for a service that is promised here but never comes.
MISSING_HARDWARE = {
    "vendor/etc/vintf/manifest": (
        "sensors", "camera", "biometrics", "gnss", "radio", "wifi", "media.c2", "bluetooth", "usb-service", "identity-default"),
    "vendor/etc/permissions": ("bluetooth", "camera", "fingerprint", "uwb", "wifi", "identity_credential", "android.virt"),
    "product/etc/permissions": ("telephony.euicc",),
    # Apps that start with the system and have nothing to do here; each takes 300 MB.
    "system/app": ("SecureElement", "PrintSpooler", "Traceur"),
    "system/priv-app": ("DeviceDiagnostics", "LocalTransport", "BuiltInPrintService", "CellBroadcast"),
    "system_ext/priv-app": ("MultiDisplayProvider", "EmulatorRadioConfig"),
    "apex": ("contexthub", "dumpstate", "threadnetwork", "uwb", "neuralnetworks", "authsecret", "cas", "rebootescrow"),
}


def drop_missing_hardware(out_root: str) -> None:
    for d, words in MISSING_HARDWARE.items():
        d = os.path.join(out_root, *d.split("/"))
        for name in os.listdir(d) if os.path.isdir(d) else []:
            if d.endswith("apex"):
                if name in ["com.android.hardware." + w for w in words]:
                    shutil.rmtree(os.path.join(d, name))
                    module = os.path.join(out_root, "vendor", "apex", name + ".apex")
                    if os.path.exists(module):
                        os.remove(module)
            elif any(w in name for w in words):
                p = os.path.join(d, name)
                shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
    core = os.path.join(out_root, "vendor", "etc", "permissions", "handheld_core_hardware.xml")
    if os.path.exists(core):
        with open(core, encoding="utf-8") as f:
            lines = f.readlines()
        gone = ("hardware.bluetooth", "hardware.camera", "hardware.location.gps", "hardware.sensor.", "hardware.telephony", "software.print", "software.backup")
        with open(core, "w", encoding="utf-8", newline="\n") as f:
            f.writelines(x for x in lines if not any('"android.' + w in x for w in gone))


def write_linkerconfig(out_root: str) -> None:
    """All libraries live in the default namespace. The others only lead there, or each would load
    a libc of its own. There is no "system": nativeloader then links the namespaces of apps to
    "default", which has to be visible."""
    lc_dir = os.path.join(out_root, "linkerconfig")
    os.makedirs(lc_dir, exist_ok=True)
    first = ["com.android.art", "com.android.conscrypt", "com.android.os.statsd", "com.android.resolv",
             "com.android.i18n", "com.android.runtime"]
    apex = os.path.join(out_root, "apex")
    others = sorted(a for a in os.listdir(apex) if a not in first and os.path.isdir(os.path.join(apex, a, "lib64")))
    paths = ["/system/${LIB}"] + [f"/apex/{a}/${{LIB}}" for a in first[1:] + others]
    # The drivers in /vendor are loaded by name, too. What /system has as well comes from there.
    paths += ["/system_ext/${LIB}", "/product/${LIB}", "/vendor/${LIB}", "/vendor/${LIB}/hw", "/vendor/${LIB}/egl"]
    search_paths = ":".join([f"/apex/{first[0]}/${{LIB}}"] + paths)
    all_ns = ",".join(["art", "conscrypt", "neuralnetworks", "adbd"] +
                      sorted(a.replace(".", "_") for a in os.listdir(apex) if a.startswith("com.android.")))
    ns_blocks = []
    for ns in ["default"] + all_ns.split(","):
        if ns == "default":
            ns_blocks.append(
                f"namespace.default.isolated = false\n"
                f"namespace.default.visible = true\n"
                f"namespace.default.search.paths = {search_paths}\n"
                f"namespace.default.asan.search.paths = {search_paths}\n"
                f"namespace.default.permitted.paths = /apex:/system:/data:/vendor:/product:/system_ext\n"
            )
        else:
            ns_blocks.append(
                f"namespace.{ns}.isolated = false\n"
                f"namespace.{ns}.visible = true\n"
                f"namespace.{ns}.links = default\n"
                f"namespace.{ns}.link.default.allow_all_shared_libs = true\n"
                f"namespace.{ns}.search.paths = /nonexistent\n"
                f"namespace.{ns}.asan.search.paths = /nonexistent\n"
                f"namespace.{ns}.permitted.paths = /apex:/system:/data:/vendor:/product:/system_ext\n"
            )
    sections_body = f"additional.namespaces = {all_ns}\n" + "\n".join(ns_blocks)
    ld_cfg = (
        "dir.system = /system/bin/\n"
        "dir.art = /apex/com.android.art/bin/\n"
        "dir.runtime = /apex/com.android.runtime/bin/\n"
        "dir.system = /vendor/\ndir.system = /system_ext/\ndir.system = /product/\ndir.system = /data/\ndir.system = /apex/\n\n"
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


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--system-img", default=os.path.join(a2w_paths.DL, "sysimg36", "system.img"))
    ap.add_argument("--digitalis-dir", default=os.path.join(a2w_paths.DL, "digitalis-16arm64_qpr2"))
    ap.add_argument("--out", default=os.path.join(a2w_paths.REPO, "android-rootfs-x86_64"))
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    symlinks: dict[str, str] = {}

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
        "/system/build.prop",
        "/init.environ.rc",
        "/system/app",
        "/system/priv-app",
        "/system/media",
        "/system/product",
        "/system/system_ext",
        "/system/vendor",
    ]
    print(f"[extract] Extracting system partition from {args.system_img} -> {args.out}...")
    with open(args.system_img, "rb") as raw_f:
        off = find_ext4_offset(raw_f, names=("system", "system_a"))
        extract_ext4_stream(raw_f, off, args.out, "/", symlinks, keep_prefixes=keep)
        try:
            other_partitions(raw_f, args.out, symlinks)
        except RuntimeError as e: # an image of the system partition alone
            print(f"[extract] {e}: no launcher, no vendor services")

    apex_dir = os.path.join(args.out, "system", "apex")
    required_apexes = ( # the framework uses classes of nearly all modules, so all are extracted
        "com.android.art",
        "com.android.runtime",
        "com.android.i18n",
        "com.android.tzdata",
        "com.android.conscrypt",
        "com.android.os.statsd",
        "com.android.resolv",
        "com.android.wifi",
    )
    for apex_dir in (apex_dir, os.path.join(args.out, "vendor", "apex")): # the latter: power, vibrator, ...
        for fname in sorted(os.listdir(apex_dir)) if os.path.isdir(apex_dir) else []:
            fpath = os.path.join(apex_dir, fname)
            if (fname.endswith(".apex") or fname.endswith(".capex")) and os.path.isfile(fpath):
                extract_apex_file(fpath, fname, args.out, symlinks)
                if not os.path.isdir(os.path.join(args.out, "apex", fname[:-5])) or not fname.endswith(".apex"):
                    os.remove(fpath) # another file name than the module's
            elif os.path.isdir(fpath):
                shutil.rmtree(fpath)

    unpack_apps(args.out)
    drop_missing_hardware(args.out)
    missing = [w for w in required_apexes if not os.path.isdir(os.path.join(args.out, "apex", w))]
    if missing:
        raise SystemExit(f"[apex] missing from the image: {', '.join(missing)}")

    # Ensure standard runtime symlinks
    if (
        "/system/bin/linker64" not in symlinks
        and not os.path.exists(os.path.join(args.out, "system", "bin", "linker64"))
        and os.path.exists(os.path.join(args.out, "apex", "com.android.runtime", "bin", "linker64"))
    ):
        symlinks["/system/bin/linker64"] = "/apex/com.android.runtime/bin/linker64"
    if (
        "/system/bin/dalvikvm64" not in symlinks
        and not os.path.exists(os.path.join(args.out, "system", "bin", "dalvikvm64"))
        and os.path.exists(os.path.join(args.out, "apex", "com.android.art", "bin", "dalvikvm64"))
    ):
        symlinks["/system/bin/dalvikvm64"] = "/apex/com.android.art/bin/dalvikvm64"

    remove_google_translation(args.out)
    overlay_digitalis(args.digitalis_dir, args.out)
    set_native_bridge_props(args.out)
    write_linkerconfig(args.out)

    for d in (
        "data/dalvik-cache/x86_64",
        "data/dalvik-cache/arm64",
        "data/local/tmp",
        "tmp",
        "proc",
        "dev",
        "sys",
    ):
        os.makedirs(os.path.join(args.out, *d.split("/")), exist_ok=True)

    tsv = os.path.join(args.out, ".wkernel-symlinks.tsv")
    with open(tsv, "w", encoding="utf-8", newline="\n") as f:
        for k in sorted(symlinks):
            f.write(f"{k}\t{symlinks[k]}\n")

    print(f"[extract] Done! {args.out} ({len(symlinks)} symlinks)")


if __name__ == "__main__":
    main()
