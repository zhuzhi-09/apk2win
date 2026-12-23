#!/usr/bin/env python3
"""Download AOSP Android 16 (API 36 r02) x86_64 system image and Digitalis (16arm64_qpr2) prebuilts.

Features:
- 8-way parallel HTTP Range download with SHA-1 verification.
- Extracts system.img as an NTFS sparse file (skips all-zero chunks) to save disk space.
- Prints source.properties and Digitalis MANIFEST.txt for version compatibility verification.
"""

import argparse
import concurrent.futures
import ctypes
import hashlib
import os
import shutil
import subprocess
import sys
import time
import urllib.request
import zipfile

import a2w_paths

SYSIMG_VERSIONS = {
    "36.0": (
        "https://dl.google.com/android/repository/sys-img/android/x86_64-36_r02.zip",
        "x86_64-36_r02.zip",
        844217077,
        "829c076e8ff448a336097ae25a355b495ba36e2c",
    ),
    "36.1": (
        "https://dl.google.com/android/repository/sys-img/google_apis/x86_64-36.1_r04.zip",
        "x86_64-36.1_r04.zip",
        1960532087,
        "15261872d5f0ae4b5728faefd0380d51b61a5b23",
    ),
}

DIGITALIS_REPO = "https://github.com/YHYxxc/vendor_digitalis_prebuilts.git"
DIGITALIS_BRANCH = "16arm64_qpr2"

FSCTL_SET_SPARSE = 0x000900C4


def sha1_file(path: str) -> str:
    h = hashlib.sha1()
    with open(path, "rb") as f:
        while True:
            b = f.read(4 * 1024 * 1024)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def download_parallel(url: str, dest: str, expected_size: int, expected_sha1: str, parts: int = 8) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(dest)), exist_ok=True)
    if os.path.exists(dest) and os.path.getsize(dest) == expected_size:
        print(f"[fetch] {dest} already exists ({expected_size} B), verifying SHA-1...")
        got = sha1_file(dest)
        if got.lower() == expected_sha1.lower():
            print(f"[fetch] SHA-1 OK: {got}")
            return
        print(f"[fetch] SHA-1 mismatch ({got} != {expected_sha1}), re-downloading...")

    tmp = dest + ".partial"
    chunk = expected_size // parts
    ranges = []
    for i in range(parts):
        start = i * chunk
        end = (expected_size - 1) if i == parts - 1 else (start + chunk - 1)
        ranges.append((i, start, end))

    # Pre-allocate single file so peak disk usage is 1x instead of 2x
    with open(tmp, "wb") as f:
        f.truncate(expected_size)

    t0 = time.time()
    downloaded = [0] * parts

    def fetch_part(idx: int, start: int, end: int) -> None:
        want = end - start + 1
        got_bytes = 0
        cur_start = start
        for attempt in range(5):
            try:
                cur_start = start + got_bytes
                req = urllib.request.Request(
                    url,
                    headers={
                        "Range": f"bytes={cur_start}-{end}",
                        "User-Agent": "apk2win-fetch/1.0",
                    },
                )
                with urllib.request.urlopen(req, timeout=30) as resp:
                    with open(tmp, "r+b") as out:
                        out.seek(cur_start)
                        while got_bytes < want:
                            buf = resp.read(min(256 * 1024, want - got_bytes))
                            if not buf:
                                break
                            out.write(buf)
                            got_bytes += len(buf)
                            downloaded[idx] = got_bytes
                if got_bytes >= want:
                    return
            except Exception as e:
                print(f"[fetch] part {idx} attempt {attempt + 1} error: {e}", flush=True)
                time.sleep(2 * (attempt + 1))
        raise RuntimeError(f"part {idx} incomplete: {got_bytes}/{want}")

    print(f"[fetch] Downloading {url} ({expected_size / (1024*1024):.1f} MiB) with {parts} connections...")
    with concurrent.futures.ThreadPoolExecutor(max_workers=parts) as ex:
        futs = [ex.submit(fetch_part, *r) for r in ranges]
        while True:
            done = sum(1 for f in futs if f.done())
            tot = sum(downloaded)
            dt = max(time.time() - t0, 0.1)
            pct = tot * 100.0 / expected_size
            spd = tot / (1024 * 1024) / dt
            print(f"\r[fetch] {pct:5.1f}% ({tot/(1024*1024):.1f}/{expected_size/(1024*1024):.1f} MiB) @ {spd:.2f} MiB/s", end="", flush=True)
            if done == parts:
                break
            time.sleep(1.0)
        print("", flush=True)
        for f in futs:
            f.result()

    print(f"[fetch] Hashing {tmp}...")
    got = sha1_file(tmp)
    if got.lower() != expected_sha1.lower():
        os.remove(tmp)
        raise RuntimeError(f"SHA-1 mismatch: got {got}, expected {expected_sha1}")
    os.replace(tmp, dest)
    print(f"[fetch] Download complete, SHA-1 OK: {got}")


def set_ntfs_sparse(f) -> bool:
    if os.name != "nt":
        return False
    import msvcrt

    handle = msvcrt.get_osfhandle(f.fileno())
    returned = ctypes.c_ulong(0)
    ok = ctypes.windll.kernel32.DeviceIoControl(
        ctypes.c_void_p(handle),
        FSCTL_SET_SPARSE,
        None,
        0,
        None,
        0,
        ctypes.byref(returned),
        None,
    )
    return bool(ok)


def extract_sparse_from_zip(zip_path: str, member: str, out_path: str) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        info = zf.getinfo(member)
        total = info.file_size
        print(f"[sparse] Extracting {member} ({total / (1024*1024):.1f} MiB logical) -> {out_path}...")
        zero_buf = bytes(64 * 1024)
        written_nonzero = 0
        with zf.open(info, "r") as src, open(out_path, "wb") as dst:
            is_sparse = set_ntfs_sparse(dst)
            print(f"[sparse] NTFS sparse flag: {is_sparse}")
            dst.truncate(total)
            off = 0
            while off < total:
                buf = src.read(64 * 1024)
                if not buf:
                    break
                if len(buf) == len(zero_buf) and buf == zero_buf:
                    pass
                elif any(buf):
                    dst.seek(off)
                    dst.write(buf)
                    written_nonzero += len(buf)
                off += len(buf)
        print(f"[sparse] Done: logical {total/(1024*1024):.1f} MiB, non-zero written {written_nonzero/(1024*1024):.1f} MiB")


def fetch_digitalis(dest_dir: str) -> None:
    if os.path.isdir(os.path.join(dest_dir, ".git")):
        print(f"[digitalis] {dest_dir} already cloned.")
        return
    os.makedirs(os.path.dirname(os.path.abspath(dest_dir)), exist_ok=True)
    print(f"[digitalis] Cloning {DIGITALIS_REPO} (branch {DIGITALIS_BRANCH}) -> {dest_dir}...")
    subprocess.run(
        ["git", "clone", "-c", "core.autocrlf=false", "--depth", "1", "--branch", DIGITALIS_BRANCH, DIGITALIS_REPO, dest_dir],
        check=True,
    )


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", choices=sorted(SYSIMG_VERSIONS.keys()), default="36.1", help="Android 16 image version (36.1 QPR2 matches Digitalis 16arm64_qpr2)")
    ap.add_argument("--dl-dir", default=os.path.join(a2w_paths.DL, "sysimg36"), help="Directory for downloaded archives")
    ap.add_argument("--digitalis-dir", default=os.path.join(a2w_paths.DL, "digitalis-16arm64_qpr2"), help="Directory for Digitalis prebuilts")
    ap.add_argument("--extract-system-img", action="store_true", help="Also extract system.img as NTFS sparse file")
    args = ap.parse_args()

    url, fname, size, sha1 = SYSIMG_VERSIONS[args.version]
    zip_path = os.path.join(args.dl_dir, fname)
    download_parallel(url, zip_path, size, sha1)
    fetch_digitalis(args.digitalis_dir)

    with zipfile.ZipFile(zip_path, "r") as zf:
        print(f"\n=== {fname} contents ===")
        for info in zf.infolist():
            print(f"  {info.filename:40s} {info.file_size / (1024*1024):8.1f} MiB")
        for cand in ["x86_64/source.properties", "x86_64/build.prop"]:
            if cand in zf.namelist():
                print(f"\n=== {cand} ===")
                print(zf.read(cand).decode("utf-8", "replace").strip())

    manifest_path = os.path.join(args.digitalis_dir, "MANIFEST.txt")
    if os.path.exists(manifest_path):
        print("\n=== Digitalis MANIFEST.txt ===")
        with open(manifest_path, "r", encoding="utf-8", errors="replace") as f:
            print(f.read().strip())

    if args.extract_system_img:
        sysimg_out = os.path.join(args.dl_dir, "system.img")
        extract_sparse_from_zip(zip_path, "x86_64/system.img", sysimg_out)


if __name__ == "__main__":
    main()
