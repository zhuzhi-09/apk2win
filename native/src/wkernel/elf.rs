//! ARM64 Linux ELF & shebang loader + initial stack builder (`argc/argv/envp/auxv`).

use goblin::elf::{program_header::PT_INTERP, program_header::PT_LOAD, Elf};

use crate::dynarmic_cpu::DynarmicSpace;

use super::process::{VmState, SIGRETURN_TRAMPOLINE};
use super::vfs::{ResolvedKind, Vfs};

const ET_EXEC: u16 = 2;
const ET_DYN: u16 = 3;

const PF_X: u32 = 1;
const PF_W: u32 = 2;
const PF_R: u32 = 4;

const AT_NULL: u64 = 0;
const AT_PHDR: u64 = 3;
const AT_PHENT: u64 = 4;
const AT_PHNUM: u64 = 5;
const AT_PAGESZ: u64 = 6;
const AT_BASE: u64 = 7;
const AT_FLAGS: u64 = 8;
const AT_ENTRY: u64 = 9;
const AT_UID: u64 = 11;
const AT_EUID: u64 = 12;
const AT_GID: u64 = 13;
const AT_EGID: u64 = 14;
const AT_PLATFORM: u64 = 15;
const AT_HWCAP: u64 = 16;
const AT_CLKTCK: u64 = 17;
const AT_SECURE: u64 = 23;
const AT_RANDOM: u64 = 25;
const AT_EXECFN: u64 = 31;

const MAIN_PIE_BIAS: u64 = 0x0040_0000;
const INTERP_BIAS: u64 = 0x0_8000_0000;
const STACK_BASE: u64 = 0x3_ef80_0000;
const STACK_SIZE: u64 = 8 * 1024 * 1024;
const STACK_TOP: u64 = STACK_BASE + STACK_SIZE;

pub struct LoadedImage {
    pub entry_pc: u64,
    pub sp: u64,
    pub brk_start: u64,
    pub resolved_exe: String,
    pub comm: String,
    pub cmdline: Vec<String>,
    pub arg_start: u64,
    pub arg_end: u64,
}

fn page_down(x: u64) -> u64 {
    x & !0xfff
}

fn page_up(x: u64) -> u64 {
    (x + 0xfff) & !0xfff
}

fn elf_flags_to_prot(p_flags: u32) -> u32 {
    let mut prot = 0u32;
    if (p_flags & PF_R) != 0 {
        prot |= 1;
    }
    if (p_flags & PF_W) != 0 {
        prot |= 2;
    }
    if (p_flags & PF_X) != 0 {
        prot |= 4;
    }
    if prot == 0 { 1 } else { prot }
}

struct MappedElf {
    entry: u64,
    bias: u64,
    phdr_vaddr: u64,
    phent: u64,
    phnum: u64,
    max_end: u64,
    interp: Option<String>,
}

fn map_elf_bytes(
    vm: &mut VmState,
    bytes: &[u8],
    default_pie_bias: u64,
    label: &str,
) -> Result<MappedElf, String> {
    let elf = Elf::parse(bytes).map_err(|e| format!("{label}: ELF parse error: {e}"))?;
    if elf.header.e_machine != 183 {
        return Err(format!(
            "{label}: expected ARM64 (EM_AARCH64=183), got {}",
            elf.header.e_machine
        ));
    }

    let bias = match elf.header.e_type {
        ET_EXEC => 0,
        ET_DYN => default_pie_bias,
        t => return Err(format!("{label}: unsupported ELF type {t}")),
    };

    let mut min_vaddr = u64::MAX;
    let mut max_end = 0u64;
    let mut phdr_vaddr = 0u64;
    let mut interp = None;

    for ph in &elf.program_headers {
        if ph.p_type == PT_INTERP && ph.p_filesz > 0 {
            let start = ph.p_offset as usize;
            let end = start + ph.p_filesz as usize;
            if end <= bytes.len() {
                let s = std::str::from_utf8(&bytes[start..end])
                    .unwrap_or("")
                    .trim_end_matches('\0')
                    .to_string();
                if !s.is_empty() {
                    interp = Some(s);
                }
            }
        }
        if ph.p_type != PT_LOAD {
            continue;
        }
        min_vaddr = min_vaddr.min(ph.p_vaddr);
        let seg_start = page_down(bias + ph.p_vaddr);
        let seg_end = page_up(bias + ph.p_vaddr + ph.p_memsz);
        max_end = max_end.max(seg_end);

        if seg_end > seg_start {
            // Map RW first so we can copy file bytes and zero BSS cleanly even when
            // adjacent segments share a page boundary.
            vm.map_range_allow_overlap(seg_start, seg_end - seg_start, 7, label)
                .map_err(|e| format!("{label}: map {seg_start:#x}..{seg_end:#x}: {e}"))?;
            vm.vmas.set_file_off(seg_start, seg_end, page_down(ph.p_offset));
        }

        if ph.p_filesz > 0 {
            let fstart = ph.p_offset as usize;
            let fend = fstart + ph.p_filesz as usize;
            if fend > bytes.len() {
                return Err(format!("{label}: truncated PT_LOAD"));
            }
            vm.space
                .write(bias + ph.p_vaddr, &bytes[fstart..fend])
                .map_err(|e| format!("{label}: write segment: {e}"))?;
        }
    }

    // Apply per-segment protections (taking union on overlapping boundary pages).
    let mut page_prots: std::collections::BTreeMap<u64, u32> = std::collections::BTreeMap::new();
    for ph in &elf.program_headers {
        if ph.p_type != PT_LOAD {
            continue;
        }
        let p = elf_flags_to_prot(ph.p_flags);
        let seg_start = page_down(bias + ph.p_vaddr);
        let seg_end = page_up(bias + ph.p_vaddr + ph.p_memsz);
        let mut addr = seg_start;
        while addr < seg_end {
            let e = page_prots.entry(addr).or_insert(0);
            *e |= p;
            addr += 0x1000;
        }
    }
    for (page, prot) in page_prots {
        vm.protect_range(page, 0x1000, prot)
            .map_err(|e| format!("{label}: protect {page:#x}: {e}"))?;
    }

    // Compute AT_PHDR in guest memory.
    let e_phoff = elf.header.e_phoff;
    for ph in &elf.program_headers {
        if ph.p_type == PT_LOAD
            && e_phoff >= ph.p_offset
            && e_phoff < ph.p_offset + ph.p_filesz
        {
            phdr_vaddr = bias + ph.p_vaddr + (e_phoff - ph.p_offset);
            break;
        }
    }
    if phdr_vaddr == 0 && min_vaddr != u64::MAX {
        phdr_vaddr = bias + min_vaddr + e_phoff;
    }

    Ok(MappedElf {
        entry: bias + elf.header.e_entry,
        bias,
        phdr_vaddr,
        phent: elf.header.e_phentsize as u64,
        phnum: elf.header.e_phnum as u64,
        max_end,
        interp,
    })
}

fn read_guest_binary(vfs: &Vfs, cwd: &str, path: &str) -> Result<(String, Vec<u8>), i64> {
    match vfs.resolve(cwd, path, true)? {
        ResolvedKind::Host {
            host_path,
            guest_path,
        } => {
            if host_path.is_dir() {
                return Err(-13); // EACCES
            }
            let bytes = std::fs::read(&host_path).map_err(super::vfs::io_to_errno)?;
            Ok((guest_path, bytes))
        }
        _ => Err(-13),
    }
}

pub fn load_program(
    vm: &mut VmState,
    vfs: &Vfs,
    cwd: &str,
    path: &str,
    orig_argv: Vec<String>,
    env: &[String],
    trace: bool,
) -> Result<LoadedImage, i64> {
    let mut cur_path = path.to_string();
    let mut cur_argv = if orig_argv.is_empty() {
        vec![path.to_string()]
    } else {
        orig_argv
    };

    // Resolve up to 4 levels of #! shebang scripts.
    let (resolved_exe, bytes) = {
        let mut depth = 0usize;
        loop {
            let (gp, data) = read_guest_binary(vfs, cwd, &cur_path)?;
            if data.starts_with(b"#!") {
                depth += 1;
                if depth > 4 {
                    return Err(-40); // ELOOP
                }
                let line_end = data
                    .iter()
                    .position(|&b| b == b'\n' || b == b'\r')
                    .unwrap_or(data.len().min(256));
                let line = std::str::from_utf8(&data[2..line_end])
                    .map_err(|_| -8)?
                    .trim();
                let mut parts = line.splitn(2, |c: char| c.is_ascii_whitespace());
                let interp = parts.next().unwrap_or("").trim();
                if interp.is_empty() {
                    return Err(-8); // ENOEXEC
                }
                let opt_arg = parts.next().map(|s| s.trim()).filter(|s| !s.is_empty());
                let mut next_argv = vec![interp.to_string()];
                if let Some(a) = opt_arg {
                    next_argv.push(a.to_string());
                }
                next_argv.push(cur_path.clone());
                next_argv.extend(cur_argv.into_iter().skip(1));
                cur_argv = next_argv;
                cur_path = interp.to_string();
                continue;
            }
            break (gp, data);
        }
    };

    let main_elf = map_elf_bytes(vm, &bytes, MAIN_PIE_BIAS, &resolved_exe).map_err(|e| {
        if trace {
            eprintln!("[wkernel] {e}");
        }
        -8 // ENOEXEC
    })?;

    let (entry_pc, interp_base) = if let Some(interp_path) = &main_elf.interp {
        let (interp_gp, interp_bytes) = read_guest_binary(vfs, "/", interp_path)?;
        let interp_elf =
            map_elf_bytes(vm, &interp_bytes, INTERP_BIAS, &interp_gp).map_err(|e| {
                if trace {
                    eprintln!("[wkernel] {e}");
                }
                -8
            })?;
        (interp_elf.entry, interp_elf.bias)
    } else {
        (main_elf.entry, 0)
    };

    // Map 8 MiB stack and sigreturn trampoline (`mov x8, #139; svc #0`).
    vm.map_range_allow_overlap(STACK_BASE, STACK_SIZE, 3, "[stack]")
        .map_err(|_| -12)?;
    vm.map_range_allow_overlap(SIGRETURN_TRAMPOLINE, 0x1000, 7, "[sigreturn]")
        .map_err(|_| -12)?;
    let tramp: [u8; 8] = [0x68, 0x11, 0x80, 0xd2, 0x01, 0x00, 0x00, 0xd4];
    vm.space
        .write(SIGRETURN_TRAMPOLINE, &tramp)
        .map_err(|_| -14)?;
    vm.protect_range(SIGRETURN_TRAMPOLINE, 0x1000, 5)
        .map_err(|_| -12)?;

    let (sp, arg_start, arg_end) = write_initial_stack(
        &vm.space,
        STACK_TOP,
        &cur_argv,
        env,
        &cur_path,
        &main_elf,
        interp_base,
    )
    .map_err(|_| -14)?;

    let comm = std::path::Path::new(&cur_argv[0])
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("sh")
        .chars()
        .take(15)
        .collect();

    Ok(LoadedImage {
        entry_pc,
        sp,
        brk_start: main_elf.max_end,
        resolved_exe,
        comm,
        cmdline: cur_argv,
        arg_start,
        arg_end,
    })
}

fn write_initial_stack(
    cpu: &DynarmicSpace,
    stack_top: u64,
    argv: &[String],
    env: &[String],
    execfn: &str,
    main_elf: &MappedElf,
    interp_base: u64,
) -> Result<(u64, u64, u64), crate::cpu::CpuError> {
    let mut sp = stack_top - 64;

    // 16 bytes for AT_RANDOM
    sp -= 16;
    let random_addr = sp;
    let rand_bytes: [u8; 16] = [
        0x77, 0x6b, 0x65, 0x72, 0x6e, 0x65, 0x6c, 0x31,
        0x91, 0xa2, 0xb3, 0xc4, 0xd5, 0xe6, 0xf7, 0x08,
    ];
    cpu.write(random_addr, &rand_bytes)?;

    // AT_PLATFORM string
    sp -= 8;
    let platform_addr = sp;
    cpu.write(platform_addr, b"aarch64\0")?;

    // AT_EXECFN string
    let execfn_bytes = [execfn.as_bytes(), &[0]].concat();
    sp -= execfn_bytes.len() as u64;
    let execfn_addr = sp;
    cpu.write(execfn_addr, &execfn_bytes)?;

    // envp strings
    let mut env_ptrs = Vec::with_capacity(env.len());
    for s in env {
        let b = [s.as_bytes(), &[0]].concat();
        sp -= b.len() as u64;
        cpu.write(sp, &b)?;
        env_ptrs.push(sp);
    }

    // argv strings: lay out argv[0] at the lowest address through argv[argc-1] at arg_end,
    // matching Linux mm->arg_start..mm->arg_end so Android's Process.setArgV0 computes a
    // positive arg block length and overwrites argv[0] in place.
    let arg_end = sp;
    let mut argv_ptrs = vec![0u64; argv.len()];
    for (i, s) in argv.iter().enumerate().rev() {
        let b = [s.as_bytes(), &[0]].concat();
        sp -= b.len() as u64;
        cpu.write(sp, &b)?;
        argv_ptrs[i] = sp;
    }
    let arg_start = sp;

    let auxv: Vec<(u64, u64)> = vec![
        (AT_PHDR, main_elf.phdr_vaddr),
        (AT_PHENT, main_elf.phent),
        (AT_PHNUM, main_elf.phnum),
        (AT_PAGESZ, 4096),
        (AT_BASE, interp_base),
        (AT_FLAGS, 0),
        (AT_ENTRY, main_elf.entry),
        (AT_UID, 0),
        (AT_EUID, 0),
        (AT_GID, 0),
        (AT_EGID, 0),
        (AT_HWCAP, 3),
        (AT_CLKTCK, 100),
        (AT_SECURE, 0),
        (AT_PLATFORM, platform_addr),
        (AT_RANDOM, random_addr),
        (AT_EXECFN, execfn_addr),
        (AT_NULL, 0),
    ];

    // Total u64 slots below aligned sp:
    // 1 (argc) + argv.len() + 1 + env.len() + 1 + auxv.len() * 2
    let slots = 1 + argv_ptrs.len() + 1 + env_ptrs.len() + 1 + auxv.len() * 2;
    let byte_size = (slots * 8) as u64;
    sp = (sp - byte_size) & !0xf;

    let mut cur = sp;
    cpu.write_u64(cur, argv_ptrs.len() as u64)?;
    cur += 8;
    for p in argv_ptrs {
        cpu.write_u64(cur, p)?;
        cur += 8;
    }
    cpu.write_u64(cur, 0)?;
    cur += 8;
    for p in env_ptrs {
        cpu.write_u64(cur, p)?;
        cur += 8;
    }
    cpu.write_u64(cur, 0)?;
    cur += 8;
    for (k, v) in auxv {
        cpu.write_u64(cur, k)?;
        cpu.write_u64(cur + 8, v)?;
        cur += 16;
    }

    Ok((sp, arg_start, arg_end))
}
