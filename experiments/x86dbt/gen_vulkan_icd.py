"""Writes the forwarding functions of vulkan-icd.c from the Vulkan headers of the NDK.

usage: gen_vulkan_icd.py <sysroot include dir> <output .inc>
"""
import re
import sys

text = open(sys.argv[1] + "/vulkan/vulkan_core.h", encoding="utf8").read()
protos = re.findall(r"VKAPI_ATTR\s+(.*?)\s*VKAPI_CALL\s+(vk\w+)\((.*?)\);", text, re.S)
own = set(re.findall(r"^OWN\(.*?,\s*(vk\w+)", open(sys.argv[3], encoding="utf8").read(), re.M)) if len(sys.argv) > 3 else set()
out, table = [], []
for ret, name, params in protos:
    params = " ".join(params.split())
    args, floats = [], False
    for i, p in enumerate([] if params == "void" else params.split(",")):
        p = p.strip()
        var = re.search(r"(\w+)(\[\d*\])?$", p)[1]
        if var == "pAllocator":
            args.append("0")  # callbacks of the guest are no use to the host
        elif re.match(r"float\s+\w+$", p):
            args.append(f"float_bits({var})")
            floats = True
        else:
            args.append(f"(uint64_t)({var})")
    call = f"host_call(HOST_{name}, (uint64_t[16]){{{', '.join(args) or '0'}}}, {int(floats)})"
    body = f"{call};" if ret == "void" else f"return ({ret}){call};"
    out.append(f"static VKAPI_ATTR {ret} VKAPI_CALL fwd_{name}({params}) {{ {body} }}")
    table.append(name)
with open(sys.argv[2], "w", newline="\n", encoding="utf8") as f:
    f.write("// Written by gen_vulkan_icd.py.\nenum {\n" + "".join(f"    HOST_{n},\n" for n in table) + "    HOST_COUNT\n};\n")
    f.write("static const char *const host_names[] = {\n" + "".join(f'    "{n}",\n' for n in table) + "};\n")
    f.write("\n".join(out) + "\n")
    f.write("static const struct { const char *name; PFN_vkVoidFunction f; } forwards[] = {\n" + "".join(f'    {{"{n}", (PFN_vkVoidFunction)fwd_{n}}},\n' for n in table) + "};\n")
print(len(table), "functions")
