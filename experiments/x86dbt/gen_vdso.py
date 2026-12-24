"""gen_vdso.py <clang> <vdso.h>: compiles vdso.c and writes it as an array."""
import os, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
so = os.path.join(tempfile.mkdtemp(), "vdso.so")
subprocess.check_call([sys.argv[1], "--target=x86_64-linux-gnu", "-O2", "-fPIC", "-ffreestanding", "-nostdlib", "-shared", "-fuse-ld=lld", "-Wl,-soname,linux-vdso.so.1", "-Wl,--hash-style=both",
                       "-Wl,--version-script," + os.path.join(here, "vdso.map"), "-Wl,-T," + os.path.join(here, "vdso.lds"), "-Wl,-z,max-page-size=4096", "-Wl,--build-id=none", "-o", so, os.path.join(here, "vdso.c")])
subprocess.check_call([os.path.join(os.path.dirname(sys.argv[1]), "llvm-strip.exe"), "--strip-unneeded", so])
b = open(so, "rb").read()
assert len(b) <= 8192, len(b)
with open(sys.argv[2], "w", newline="\n") as f:
    f.write("// Made by gen_vdso.py from vdso.c.\nstatic const unsigned char VDSO[] = {\n")
    for i in range(0, len(b), 32):
        f.write("    " + ",".join(map(str, b[i:i + 32])) + ",\n")
    f.write("};\n")
print(len(b), "bytes")
