//! CLI entrypoint for `wkernel`: runs an ARM64 Linux shell/command directly on Windows.

use std::path::PathBuf;

use a2w_native::wkernel::{run_cli, CliConfig};

fn find_default_rootfs() -> PathBuf {
    if let Ok(env_p) = std::env::var("WKERNEL_ROOTFS") {
        let p = PathBuf::from(env_p);
        if p.is_dir() {
            return p;
        }
    }
    if let Ok(exe) = std::env::current_exe() {
        for anc in exe.ancestors() {
            let cand = anc.join("linux-rootfs");
            if cand.is_dir() {
                return cand;
            }
        }
    }
    PathBuf::from("linux-rootfs")
}

fn main() {
    // The main thread runs a guest thread too (and snapshot restore): commit its stack now,
    // while memory is plentiful, so it cannot die of a refused stack-growth commit later.
    let _ = a2w_native::wkernel::hoststack::precommit(a2w_native::wkernel::hoststack::GUEST_STACK_COMMIT);
    let mut args = std::env::args().skip(1).peekable();
    let mut rootfs: Option<PathBuf> = None;
    let mut cwd = "/root".to_string();
    let mut trace = std::env::var("WKERNEL_TRACE").is_ok_and(|v| v == "1");
    let mut env: Vec<String> = Vec::new();
    let mut cmd: Vec<String> = Vec::new();
    let mut restore: Option<PathBuf> = None;
    let mut zygote: Option<PathBuf> = None;

    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--rootfs" => {
                if let Some(p) = args.next() {
                    rootfs = Some(PathBuf::from(p));
                }
            }
            "--cwd" => {
                if let Some(c) = args.next() {
                    cwd = c;
                }
            }
            "--env" => {
                if let Some(kv) = args.next() {
                    env.push(kv);
                }
            }
            "--trace" => trace = true,
            "--restore" => {
                if let Some(p) = args.next() {
                    restore = Some(PathBuf::from(p));
                }
            }
            "--zygote" => {
                if let Some(p) = args.next() {
                    zygote = Some(PathBuf::from(p));
                }
            }
            "--help" | "-h" => {
                println!("Usage: wkernel [--rootfs <dir>] [--cwd <dir>] [--env KEY=VAL]... [--trace] [--restore <snapshot>] [--zygote <snapshot>] [command [args...]]");
                println!("  --zygote: guest execve(\"/dev/wkzygote\", argv) replaces the calling process with the snapshot");
                return;
            }
            "--" => {
                cmd.extend(args);
                break;
            }
            _ => {
                cmd.push(arg);
                cmd.extend(args);
                break;
            }
        }
    }

    let rootfs = rootfs.unwrap_or_else(find_default_rootfs);
    let code = run_cli(CliConfig {
        rootfs,
        cwd,
        env,
        cmd,
        trace,
        restore,
        zygote,
    });
    std::process::exit(code);
}
