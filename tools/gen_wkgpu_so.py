#!/usr/bin/env python3
"""Generate android-rootfs/vendor/lib64/egl/libGLES_wkernel.so from native/src/gl_sigs.rs."""

from pathlib import Path
import re
import struct

ROOT = Path(__file__).resolve().parents[1]
GL_SIGS = ROOT / "native" / "src" / "gl_sigs.rs"
OUT_SO = ROOT / "android-rootfs" / "vendor" / "lib64" / "egl" / "libGLES_wkernel.so"
SONAME = "libGLES_wkernel.so"
GPU_SVC_IMM = 0x7747


def parse_sigs() -> list[str]:
    text = GL_SIGS.read_text(encoding="utf-8")
    names = re.findall(r'\("([^"]+)",\s*"[^"]+"\)', text)
    if not names:
        raise RuntimeError(f"No SIGS found in {GL_SIGS}")
    return names


def elf_hash(name: str) -> int:
    h = 0
    for b in name.encode("ascii"):
        h = ((h << 4) + b) & 0xFFFFFFFF
        g = h & 0xF0000000
        if g:
            h ^= g >> 24
        h &= ~g
    return h


def align_up(v: int, a: int) -> int:
    return (v + a - 1) & ~(a - 1)


def build_so(names: list[str]) -> bytes:
    n = len(names)
    assert n < 65536, f"Too many symbols ({n}) for movz w16, #imm"

    # Build .dynstr
    dynstr = bytearray(b"\x00")
    soname_off = len(dynstr)
    dynstr.extend(SONAME.encode("ascii") + b"\x00")
    sym_name_offs = [0]
    for nm in names:
        sym_name_offs.append(len(dynstr))
        dynstr.extend(nm.encode("ascii") + b"\x00")

    # Build .hash (SysV)
    nbucket = 1021
    nchain = n + 1
    buckets = [0] * nbucket
    chains = [0] * nchain
    for idx in range(1, nchain):
        h = elf_hash(names[idx - 1]) % nbucket
        chains[idx] = buckets[h]
        buckets[h] = idx
    hash_bytes = struct.pack(f"<II{nbucket}I{nchain}I", nbucket, nchain, *buckets, *chains)

    ehdr_size = 64
    phnum = 5
    phdr_size = 56
    hash_off = align_up(ehdr_size + phnum * phdr_size, 8)
    symtab_off = align_up(hash_off + len(hash_bytes), 8)
    symtab_size = nchain * 24
    strtab_off = align_up(symtab_off + symtab_size, 8)
    text_off = align_up(strtab_off + len(dynstr), 16)

    # 3 instructions (12 bytes) per symbol:
    #   movz w16, #i       -> 0x52800010 | ((i & 0xffff) << 5)
    #   svc  #0x7747       -> 0xd4000001 | (0x7747 << 5)
    #   ret                -> 0xd65f03c0
    svc_insn = 0xD4000001 | (GPU_SVC_IMM << 5)
    ret_insn = 0xD65F03C0
    text = bytearray(n * 12)
    symtab = bytearray(symtab_size)
    # symbol 0 stays all zeros (STN_UNDEF)
    for i in range(n):
        addr = text_off + i * 12
        movz_insn = 0x52800010 | ((i & 0xFFFF) << 5)
        struct.pack_into("<III", text, i * 12, movz_insn, svc_insn, ret_insn)
        # Elf64_Sym: st_name(I), st_info(B), st_other(B), st_shndx(H=4 .text), st_value(Q), st_size(Q)
        struct.pack_into("<IBBHQQ", symtab, (i + 1) * 24, sym_name_offs[i + 1], 0x12, 0, 4, addr, 12)

    seg0_end = text_off + len(text)
    seg1_off = align_up(seg0_end, 0x1000)

    dyn_entries = [
        (14, soname_off),       # DT_SONAME
        (4, hash_off),          # DT_HASH
        (5, strtab_off),        # DT_STRTAB
        (6, symtab_off),        # DT_SYMTAB
        (10, len(dynstr)),      # DT_STRSZ
        (11, 24),               # DT_SYMENT
        (30, 0),                # DT_FLAGS
        (0, 0),                 # DT_NULL
    ]
    dyn_bytes = b"".join(struct.pack("<qQ", tag, val) for tag, val in dyn_entries)

    sh_names = ["", ".hash", ".dynsym", ".dynstr", ".text", ".dynamic", ".shstrtab"]
    shstrtab = bytearray()
    sh_name_offs = []
    for s in sh_names:
        sh_name_offs.append(len(shstrtab))
        shstrtab.extend(s.encode("ascii") + b"\x00")

    shstrtab_off = seg1_off + len(dyn_bytes)
    shdr_off = align_up(shstrtab_off + len(shstrtab), 8)
    # 7 Elf64_Shdr entries (<IIQQQQIIQQ):
    # 0: SHT_NULL
    # 1: .hash (SHT_HASH=5, link=2 .dynsym)
    # 2: .dynsym (SHT_DYNSYM=11, link=3 .dynstr, info=1)
    # 3: .dynstr (SHT_STRTAB=3)
    # 4: .text (SHT_PROGBITS=1)
    # 5: .dynamic (SHT_DYNAMIC=6, link=3 .dynstr)
    # 6: .shstrtab (SHT_STRTAB=3)
    shdrs = [
        (0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (sh_name_offs[1], 5, 2, hash_off, hash_off, len(hash_bytes), 2, 0, 8, 4),
        (sh_name_offs[2], 11, 2, symtab_off, symtab_off, symtab_size, 3, 1, 8, 24),
        (sh_name_offs[3], 3, 2, strtab_off, strtab_off, len(dynstr), 0, 0, 1, 0),
        (sh_name_offs[4], 1, 6, text_off, text_off, len(text), 0, 0, 16, 0),
        (sh_name_offs[5], 6, 3, seg1_off, seg1_off, len(dyn_bytes), 3, 0, 8, 16),
        (sh_name_offs[6], 3, 0, 0, shstrtab_off, len(shstrtab), 0, 0, 1, 0),
    ]
    shdr_bytes = b"".join(struct.pack("<IIQQQQIIQQ", *sh) for sh in shdrs)

    total_size = shdr_off + len(shdr_bytes)
    img = bytearray(total_size)

    # ELF64 header
    e_ident = b"\x7fELF\x02\x01\x01" + b"\x00" * 9
    struct.pack_into(
        "<16sHHIQQQIHHHHHH",
        img,
        0,
        e_ident,
        3,          # ET_DYN
        183,        # EM_AARCH64
        1,          # EV_CURRENT
        text_off,   # e_entry
        ehdr_size,  # e_phoff
        shdr_off,   # e_shoff
        0,          # e_flags
        ehdr_size,
        phdr_size,
        phnum,
        64,         # e_shentsize (sizeof(Elf64_Shdr))
        len(shdrs), # e_shnum
        6,          # e_shstrndx (.shstrtab)
    )

    phdrs = [
        # PT_PHDR (R)
        (6, 4, ehdr_size, ehdr_size, ehdr_size, phnum * phdr_size, phnum * phdr_size, 8),
        # PT_LOAD seg0 (R|X)
        (1, 5, 0, 0, 0, seg0_end, seg0_end, 0x1000),
        # PT_LOAD seg1 (R|W)
        (1, 6, seg1_off, seg1_off, seg1_off, len(dyn_bytes), len(dyn_bytes), 0x1000),
        # PT_DYNAMIC (R|W)
        (2, 6, seg1_off, seg1_off, seg1_off, len(dyn_bytes), len(dyn_bytes), 8),
        # PT_GNU_STACK (R|W)
        (0x6474E551, 6, 0, 0, 0, 0, 0, 16),
    ]
    for idx, ph in enumerate(phdrs):
        struct.pack_into("<IIQQQQQQ", img, ehdr_size + idx * phdr_size, *ph)

    img[hash_off:hash_off + len(hash_bytes)] = hash_bytes
    img[symtab_off:symtab_off + symtab_size] = symtab
    img[strtab_off:strtab_off + len(dynstr)] = dynstr
    img[text_off:text_off + len(text)] = text
    img[seg1_off:seg1_off + len(dyn_bytes)] = dyn_bytes
    img[shstrtab_off:shstrtab_off + len(shstrtab)] = shstrtab
    img[shdr_off:shdr_off + len(shdr_bytes)] = shdr_bytes

    return bytes(img)


def main() -> None:
    names = parse_sigs()
    elf = build_so(names)
    OUT_SO.parent.mkdir(parents=True, exist_ok=True)
    OUT_SO.write_bytes(elf)
    print(f"Generated {OUT_SO} ({len(elf)} bytes, {len(names)} symbols)")


if __name__ == "__main__":
    main()
