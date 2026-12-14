//! ELF64 AArch64 shared-object loader: maps PT_LOAD segments into the guest and collects what the
//! linker needs (exports, relocations, DT_NEEDED, initializers). Relocations are applied by the
//! runtime once it can resolve imports.

use crate::cpu::{err, Cpu, Result};
use goblin::elf::{program_header::{PT_LOAD, PT_PHDR}, sym, Elf};
use std::collections::HashMap;

pub const R_AARCH64_ABS64: u32 = 257;
pub const R_AARCH64_GLOB_DAT: u32 = 1025;
pub const R_AARCH64_JUMP_SLOT: u32 = 1026;
pub const R_AARCH64_RELATIVE: u32 = 1027;
pub const R_AARCH64_TLS_TPREL64: u32 = 1030;
pub const R_AARCH64_TLSDESC: u32 = 1031;
pub const R_AARCH64_IRELATIVE: u32 = 1032;

const DT_RELR: u64 = 36;
const DT_RELRSZ: u64 = 35;
const DT_INIT: u64 = 12;
const DT_INIT_ARRAY: u64 = 25;
const DT_INIT_ARRAYSZ: u64 = 27;
const DT_ANDROID_RELA: u64 = 0x6000_0011;
const DT_ANDROID_RELASZ: u64 = 0x6000_0012;

pub struct Lib {
    pub name: String,
    /// Guest path, as /proc/self/maps shows it (the runtime fills it in after loading).
    pub path: String,
    /// Mapped PT_LOAD segments as /proc/self/maps lists them: page-aligned start and end,
    /// p_flags (PF_X 1, PF_W 2, PF_R 4) and page-aligned file offset.
    pub segments: Vec<(u64, u64, u32, u64)>,
    /// Set when the file only parsed after sanitising (see `loadable`): guest address and count
    /// of .dynsym, guest address and size of .dynstr. Such libraries decrypt their own symbol
    /// names in their initializers, so the runtime reads the exports again from memory then.
    pub rescan: Option<(u64, usize, u64, u64)>,
    pub base: u64,
    /// Added to the file's virtual addresses (base minus the lowest PT_LOAD address).
    pub bias: u64,
    pub size: u64,
    pub exports: HashMap<String, u64>,
    pub needed: Vec<String>,
    pub init: Option<u64>,
    /// Address and entry count of DT_INIT_ARRAY (read after relocation).
    pub init_array: (u64, usize),
    /// Guest address of the library's program header table and its entry count, as
    /// `dl_iterate_phdr` reports them (`dlpi_phdr`, `dlpi_phnum`). The table is inside the first
    /// PT_LOAD, so it is already mapped and readable by the guest.
    pub phdr: u64,
    pub phnum: u32,
    /// Guest address of the library's path as a C string, allocated the first time
    /// `dl_iterate_phdr` runs (`dlpi_name`); 0 until then.
    pub name_addr: u64,
}

pub struct Reloc {
    pub offset: u64,
    pub kind: u32,
    pub addend: i64,
    /// Symbol name, empty for symbol-less relocations (RELATIVE).
    pub sym: String,
    pub weak: bool,
}

pub fn page_up(v: u64) -> u64 {
    (v + 0xfff) & !0xfff
}

/// Size of the guest range the library needs (from its lowest to its highest PT_LOAD byte).
pub fn image_size(bytes: &[u8]) -> Result<u64> {
    let bytes = &*loadable(bytes);
    let elf = parse(bytes)?;
    let (lo, hi) = span(&elf);
    Ok(page_up(hi - lo))
}

/// The file as the loader parses it. Android's linker reads only the program headers and the
/// dynamic segment; hardened libraries (NetEase Yidun's libnesec.so) garble the section headers
/// and their name table on purpose, which goblin refuses ("invalid utf8"). If the full parse
/// fails, parse a copy whose section header table is dropped (e_shoff, e_shnum, e_shstrndx = 0).
fn loadable(bytes: &[u8]) -> std::borrow::Cow<'_, [u8]> {
    if bytes.len() < 64 || Elf::parse(bytes).is_ok() {
        return std::borrow::Cow::Borrowed(bytes);
    }
    let mut copy = bytes.to_vec();
    copy[0x28..0x30].fill(0); // e_shoff
    copy[0x3c..0x40].fill(0); // e_shnum, e_shstrndx
    // libnesec.so also keeps encrypted bytes at the front of its dynamic string table; the names
    // anything refers to (imports, DT_NEEDED, DT_SONAME) are plain ASCII further in, but goblin
    // checks the whole table as UTF-8. Replace non-ASCII bytes in place: offsets and the NUL
    // terminators stay where they are, so every real name reads the same.
    if Elf::parse(&copy).is_err() {
        if let Some((off, len)) = dynstr_range(&copy) {
            for b in &mut copy[off..off + len] {
                if *b >= 0x80 {
                    *b = b'?';
                }
            }
        }
    }
    std::borrow::Cow::Owned(copy)
}

/// File range of the dynamic string table (DT_STRTAB, DT_STRSZ), read straight from the program
/// headers without goblin.
fn dynstr_range(b: &[u8]) -> Option<(usize, usize)> {
    let u16_at = |o: usize| Some(u16::from_le_bytes(b.get(o..o + 2)?.try_into().ok()?));
    let u32_at = |o: usize| Some(u32::from_le_bytes(b.get(o..o + 4)?.try_into().ok()?));
    let u64_at = |o: usize| Some(u64::from_le_bytes(b.get(o..o + 8)?.try_into().ok()?));
    let phoff = u64_at(0x20)? as usize;
    let phnum = u16_at(0x38)? as usize;
    let phdr = |i: usize| -> Option<(u32, u64, u64, u64)> {
        let p = phoff + i * 56;
        Some((u32_at(p)?, u64_at(p + 8)?, u64_at(p + 16)?, u64_at(p + 32)?)) // type, offset, vaddr, filesz
    };
    let to_offset = |vaddr: u64| -> Option<usize> {
        (0..phnum).filter_map(phdr).find_map(|(t, off, va, fs)| {
            (t == PT_LOAD && vaddr >= va && vaddr < va + fs).then(|| (vaddr - va + off) as usize)
        })
    };
    let (_, dyn_off, _, dyn_size) = (0..phnum).filter_map(phdr).find(|p| p.0 == 2)?; // PT_DYNAMIC
    let (mut strtab, mut strsz) = (None, None);
    for i in 0..dyn_size as usize / 16 {
        let tag = u64_at(dyn_off as usize + i * 16)?;
        let val = u64_at(dyn_off as usize + i * 16 + 8)?;
        match tag {
            0 => break,
            5 => strtab = Some(val),  // DT_STRTAB
            10 => strsz = Some(val), // DT_STRSZ
            _ => {}
        }
    }
    let off = to_offset(strtab?)?;
    let len = strsz? as usize;
    (off + len <= b.len()).then_some((off, len))
}

fn parse(bytes: &[u8]) -> Result<Elf<'_>> {
    let elf = Elf::parse(bytes).or_else(|e| err(format!("not an ELF file: {e}")))?;
    if !elf.is_64 || elf.header.e_machine != goblin::elf::header::EM_AARCH64 {
        return err(format!("not an arm64 library (machine {})", elf.header.e_machine));
    }
    Ok(elf)
}

fn span(elf: &Elf) -> (u64, u64) {
    let loads = elf.program_headers.iter().filter(|p| p.p_type == PT_LOAD);
    let lo = loads.clone().map(|p| p.p_vaddr & !0xfff).min().unwrap_or(0);
    let hi = loads.map(|p| p.p_vaddr + p.p_memsz).max().unwrap_or(0);
    (lo, hi)
}

/// Maps the library at `base` (already reserved, `image_size` bytes) and returns its
/// description plus the relocations still to apply.
pub fn load(cpu: &mut dyn Cpu, bytes: &[u8], name: &str, base: u64) -> Result<(Lib, Vec<Reloc>)> {
    // Segments are mapped from the file as it is; only the parse may see the sanitised copy.
    let original = bytes;
    let sanitised = loadable(bytes);
    let rescanned = matches!(sanitised, std::borrow::Cow::Owned(_));
    let bytes = &*sanitised;
    let elf = parse(bytes)?;
    let (lo, hi) = span(&elf);
    let load_bias = base - lo;
    cpu.map(base, page_up(hi - lo))?;
    for ph in elf.program_headers.iter().filter(|p| p.p_type == PT_LOAD) {
        let off = ph.p_offset as usize;
        let len = ph.p_filesz as usize;
        if off + len > bytes.len() {
            return err(format!("{name}: segment outside the file"));
        }
        cpu.write(load_bias + ph.p_vaddr, &original[off..off + len])?;
        // The rest up to p_memsz (.bss) is already zero in freshly mapped memory.
    }

    let mut exports = HashMap::new();
    for s in elf.dynsyms.iter() {
        let bind = s.st_bind();
        if s.st_shndx == 0 || s.st_name == 0 || !(bind == sym::STB_GLOBAL || bind == sym::STB_WEAK) {
            continue;
        }
        if let Some(n) = elf.dynstrtab.get_at(s.st_name) {
            exports.entry(n.to_string()).or_insert(load_bias + s.st_value);
        }
    }

    let sym_of = |idx: usize| -> (String, bool) {
        if idx == 0 {
            return (String::new(), false);
        }
        match elf.dynsyms.get(idx) {
            Some(s) => (
                elf.dynstrtab.get_at(s.st_name).unwrap_or("").to_string(),
                s.st_bind() == sym::STB_WEAK,
            ),
            None => (String::new(), false),
        }
    };

    let mut relocs = Vec::new();
    for r in elf.dynrelas.iter().chain(elf.pltrelocs.iter()).chain(elf.dynrels.iter()) {
        let (sym, weak) = sym_of(r.r_sym);
        relocs.push(Reloc { offset: load_bias + r.r_offset, kind: r.r_type, addend: r.r_addend.unwrap_or(0), sym, weak });
    }

    let mut init = None;
    let mut init_array = (0, 0);
    if let Some(d) = &elf.dynamic {
        let tag = |t: u64| d.dyns.iter().find(|x| x.d_tag == t).map(|x| x.d_val);
        // Goblin's DynamicInfo converts these pointers to file offsets; runtime calls need the
        // original ELF virtual addresses from the dynamic tags instead.
        init = tag(DT_INIT).filter(|&addr| addr != 0).map(|addr| load_bias + addr);
        if let (Some(addr), Some(size)) = (tag(DT_INIT_ARRAY), tag(DT_INIT_ARRAYSZ)) {
            init_array = (load_bias + addr, (size / 8) as usize);
        }
        // RELR: compact RELATIVE relocations (address + bitmap words).
        if let (Some(addr), Some(size)) = (tag(DT_RELR), tag(DT_RELRSZ)) {
            let off = vaddr_to_offset(&elf, addr)?;
            let words = &bytes[off..off + size as usize];
            let mut where_ = 0u64;
            for w in words.chunks_exact(8) {
                let entry = u64::from_le_bytes(w.try_into().unwrap());
                if entry & 1 == 0 {
                    relocs.push(relative(load_bias + entry));
                    where_ = entry + 8;
                } else {
                    let mut bits = entry >> 1;
                    let mut i = 0;
                    while bits != 0 {
                        if bits & 1 != 0 {
                            relocs.push(relative(load_bias + where_ + i * 8));
                        }
                        bits >>= 1;
                        i += 1;
                    }
                    where_ += 63 * 8;
                }
            }
        }
        // Android packed relocations ("APS2" + SLEB128 groups).
        if let (Some(addr), Some(size)) = (tag(DT_ANDROID_RELA), tag(DT_ANDROID_RELASZ)) {
            let off = vaddr_to_offset(&elf, addr)?;
            let data = &bytes[off..off + size as usize];
            for (offset, info, addend) in unpack_aps2(data)? {
                let (sym, weak) = sym_of((info >> 32) as usize);
                relocs.push(Reloc { offset: load_bias + offset, kind: info as u32, addend, sym, weak });
            }
        }
    }

    // Where the program header table ended up in guest memory. PT_PHDR names it when present;
    // otherwise the table sits at its own file offset inside whichever PT_LOAD maps it. Both are
    // what the linker itself does before handing the address to dl_iterate_phdr callbacks.
    let phdr = elf
        .program_headers
        .iter()
        .find(|p| p.p_type == PT_PHDR)
        .map(|p| load_bias + p.p_vaddr)
        .or_else(|| {
            let e_phoff = elf.header.e_phoff;
            elf.program_headers
                .iter()
                .filter(|p| p.p_type == PT_LOAD)
                .find(|p| e_phoff >= p.p_offset && e_phoff < p.p_offset + p.p_filesz)
                .map(|p| load_bias + p.p_vaddr + (e_phoff - p.p_offset))
        })
        .unwrap_or(0);

    let lib = Lib {
        name: name.to_string(),
        path: format!("/system/lib64/{name}"),
        segments: elf
            .program_headers
            .iter()
            .filter(|p| p.p_type == PT_LOAD)
            .map(|p| {
                let start = (load_bias + p.p_vaddr) & !0xfff;
                (start, page_up(load_bias + p.p_vaddr + p.p_memsz), p.p_flags, p.p_offset & !0xfff)
            })
            .collect(),
        rescan: if rescanned {
            elf.dynamic.as_ref().and_then(|d| {
                let tag = |t: u64| d.dyns.iter().find(|x| x.d_tag == t).map(|x| x.d_val);
                Some((load_bias + tag(6)?, elf.dynsyms.len(), load_bias + tag(5)?, tag(10)?)) // DT_SYMTAB, DT_STRTAB, DT_STRSZ
            })
        } else {
            None
        },
        base,
        bias: load_bias,
        size: page_up(hi - lo),
        exports,
        needed: elf.libraries.iter().map(|s| s.to_string()).collect(),
        init,
        init_array,
        phdr,
        phnum: elf.header.e_phnum as u32,
        name_addr: 0,
    };
    Ok((lib, relocs))
}

fn relative(at: u64) -> Reloc {
    // RELR entries are implicit-addend: the value already in memory is the addend.
    Reloc { offset: at, kind: u32::MAX, addend: 0, sym: String::new(), weak: false }
}

/// Kind used for RELR entries: add the load bias to the word in place.
pub const RELR_IMPLICIT: u32 = u32::MAX;

fn vaddr_to_offset(elf: &Elf, vaddr: u64) -> Result<usize> {
    for ph in elf.program_headers.iter().filter(|p| p.p_type == PT_LOAD) {
        if vaddr >= ph.p_vaddr && vaddr < ph.p_vaddr + ph.p_filesz {
            return Ok((vaddr - ph.p_vaddr + ph.p_offset) as usize);
        }
    }
    err(format!("address {vaddr:#x} not in a loaded segment"))
}

fn sleb(data: &[u8], pos: &mut usize) -> Result<i64> {
    let mut result: i64 = 0;
    let mut shift = 0;
    loop {
        let Some(&b) = data.get(*pos) else { return err("truncated packed relocations") };
        *pos += 1;
        result |= ((b & 0x7f) as i64) << shift;
        shift += 7;
        if b & 0x80 == 0 {
            if shift < 64 && b & 0x40 != 0 {
                result |= -1i64 << shift;
            }
            return Ok(result);
        }
    }
}

fn unpack_aps2(data: &[u8]) -> Result<Vec<(u64, u64, i64)>> {
    if data.len() < 4 || &data[..4] != b"APS2" {
        return err("unknown packed relocation format");
    }
    const BY_INFO: i64 = 1;
    const BY_OFFSET_DELTA: i64 = 2;
    const BY_ADDEND: i64 = 4;
    const HAS_ADDEND: i64 = 8;
    let mut pos = 4;
    let count = sleb(data, &mut pos)? as usize;
    let mut offset = sleb(data, &mut pos)? as u64;
    let mut out = Vec::with_capacity(count);
    let (mut info, mut addend) = (0u64, 0i64);
    while out.len() < count {
        let group = sleb(data, &mut pos)? as usize;
        let flags = sleb(data, &mut pos)?;
        let delta = if flags & BY_OFFSET_DELTA != 0 { sleb(data, &mut pos)? as u64 } else { 0 };
        if flags & BY_INFO != 0 {
            info = sleb(data, &mut pos)? as u64;
        }
        if flags & HAS_ADDEND != 0 && flags & BY_ADDEND != 0 {
            addend = addend.wrapping_add(sleb(data, &mut pos)?);
        } else if flags & HAS_ADDEND == 0 {
            addend = 0;
        }
        for _ in 0..group {
            offset = offset.wrapping_add(if flags & BY_OFFSET_DELTA != 0 { delta } else { sleb(data, &mut pos)? as u64 });
            if flags & BY_INFO == 0 {
                info = sleb(data, &mut pos)? as u64;
            }
            if flags & HAS_ADDEND != 0 && flags & BY_ADDEND == 0 {
                addend = addend.wrapping_add(sleb(data, &mut pos)?);
            }
            out.push((offset, info, addend));
        }
    }
    Ok(out)
}
