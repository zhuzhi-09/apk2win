"""Writes both ends of the OpenGL ES forwarding from the headers of the NDK: the functions of the
guest's driver (gl-driver.c) and what the display helper does with their commands (linux_gl.inc).

usage: gen_gl.py <sysroot include dir> <gl-driver.c> <guest .inc> <host .inc>

A command is {u32 function, u32 bytes}, the arguments as u64 each (a pointer takes two: value and
length), and the data that the pointers point to. See gl_put() in gl-driver.c.
"""
import re
import sys

inc, driver, guest_out, host_out = sys.argv[1:5]
PROTO = r"GL_APICALL\s+(.*?)\s*GL_APIENTRY\s+(gl\w+)\s*\((.*?)\);"
protos = re.findall(PROTO, open(inc + "/GLES3/gl3.h", encoding="utf8").read(), re.S)
ext = {n: (r, n, a) for r, n, a in re.findall(PROTO, open(inc + "/GLES2/gl2ext.h", encoding="utf8").read(), re.S)}
protos += [ext["glDiscardFramebufferEXT"]]
OWN_TEXT = open(driver, encoding="utf8").read()
own = set(re.findall(r"^OWN\(.*?,\s*(gl\w+)", OWN_TEXT, re.M))

STR = "strlen(%s) + 1"
IMAGE2 = "gl_unpack_bytes(width, height, 1, format, type)"
IMAGE3 = "gl_unpack_bytes(width, height, depth, format, type)"
# Bytes behind a pointer. PROBE: as many as the host's library writes. RAW: may be an offset in a buffer.
sizes = {
    "glBufferData": {"data": "size"}, "glBufferSubData": {"data": "size"},
    "glCompressedTexImage2D": {"data": "UNPACK imageSize"}, "glCompressedTexSubImage2D": {"data": "UNPACK imageSize"},
    "glCompressedTexImage3D": {"data": "UNPACK imageSize"}, "glCompressedTexSubImage3D": {"data": "UNPACK imageSize"},
    "glTexImage2D": {"pixels": "UNPACK " + IMAGE2}, "glTexSubImage2D": {"pixels": "UNPACK " + IMAGE2},
    "glTexImage3D": {"pixels": "UNPACK " + IMAGE3}, "glTexSubImage3D": {"pixels": "UNPACK " + IMAGE3},
    "glShaderBinary": {"shaders": "count * 4", "binary": "length"}, "glProgramBinary": {"binary": "length"},
    "glTexParameterfv": {"params": "pname == 0x1004 ? 16 : 4"}, "glTexParameteriv": {"params": "pname == 0x1004 ? 16 : 4"},
    "glSamplerParameterfv": {"param": "pname == 0x1004 ? 16 : 4"}, "glSamplerParameteriv": {"param": "pname == 0x1004 ? 16 : 4"},
    "glVertexAttribI4iv": {"v": "16"}, "glVertexAttribI4uiv": {"v": "16"},
    "glClearBufferfv": {"value": "buffer == 0x1800 ? 16 : 4"}, "glClearBufferiv": {"value": "buffer == 0x1800 ? 16 : 4"},
    "glClearBufferuiv": {"value": "buffer == 0x1800 ? 16 : 4"}, "glDrawBuffers": {"bufs": "n * 4"},
    "glInvalidateFramebuffer": {"attachments": "numAttachments * 4"}, "glInvalidateSubFramebuffer": {"attachments": "numAttachments * 4"},
    "glDiscardFramebufferEXT": {"attachments": "numAttachments * 4"},
    "glGetActiveUniformsiv": {"uniformIndices": "uniformCount * 4", "params": "uniformCount * 4"},
    "glGetUniformIndices": {"uniformIndices": "uniformCount * 4"},
    "glGetShaderPrecisionFormat": {"range": "8", "precision": "4"},
    "glGetAttachedShaders": {"count": "4", "shaders": "maxCount * 4"},
    "glGetInternalformativ": {"params": "bufSize * 4"}, "glGetSynciv": {"values": "bufSize * 4"},
    "glGetProgramBinary": {"binary": "bufSize", "binaryFormat": "4"},
    "glDrawElements": {"indices": "INDEX count"}, "glDrawElementsInstanced": {"indices": "INDEX count"}, "glDrawRangeElements": {"indices": "INDEX count"},
}
skip = {"glVertexAttribPointer", "glVertexAttribIPointer", "glGetVertexAttribPointerv", "glGetBufferPointerv", "glMapBufferRange", "glReadPixels"}  # written by hand at both ends
HOST = {"void": "void", "GLboolean": "u8", "GLubyte": "u8", "GLchar": "char", "GLfloat": "float", "GLint": "i32", "GLsizei": "i32", "GLenum": "u32", "GLuint": "u32", "GLbitfield": "u32",
        "GLintptr": "i64", "GLsizeiptr": "i64", "GLint64": "i64", "GLuint64": "u64", "GLsync": "void*"}


def size_of(fn, var, typ, names):
    """(size, probe element or 0) of a pointer."""
    s = sizes.get(fn, {}).get(var)
    if s:
        return s, 0
    if "GLchar" in typ and typ.startswith("const"):
        return STR % var, 0
    m = re.match(r"glUniform(\d)\w+v$", fn)
    if m:
        return f"(int64_t)count * {int(m[1]) * 4}", 0
    m = re.match(r"glUniformMatrix(\d)(?:x(\d))?fv$", fn)
    if m:
        return f"(int64_t)count * {int(m[1]) * int(m[2] or m[1]) * 4}", 0
    m = re.match(r"glVertexAttrib(\d)fv$", fn)
    if m:
        return str(int(m[1]) * 4), 0
    if re.match(r"gl(Gen|Delete)", fn):
        return ("n" if "n" in names else "count") + " * 4", 0
    if var in ("length", "size", "type"):
        return "4", 0
    if "GLchar" in typ:
        return "bufSize", 0
    if fn.startswith("glGet"):
        return "0", 8 if "64" in typ else 1 if "GLboolean" in typ else 4
    raise SystemExit(f"{fn}: how long is {typ} {var}?")


guest, host, names_out, table = [], [], [], []
for ret, fn, params in protos:
    if fn in skip:
        table.append(fn)
        continue
    params = " ".join(params.split())
    ps = []
    for p in [] if params == "void" else params.split(","):
        m = re.match(r"\s*(.*?)\s*(\w+)$", p)
        ps.append((m[1], m[2]))
    names = [v for _, v in ps]
    k = len(names_out)
    names_out.append(fn)
    table.append(fn)
    slots, blobs, outs, hargs, htypes, hpre = 0, [], [], [], [], []
    sets = []
    for typ, var in ps:
        i = slots
        if "*const*" in typ:  # strings, one after the other
            sets.append(f"a[{i}] = 1; a[{i + 1}] = 0; uint64_t strs_len; char *strs = gl_join({'uniformCount' if fn == 'glGetUniformIndices' else 'count'}, {var}, &strs_len);")
            blobs.append((i, "strs", "strs_len"))
            hargs.append(f"strs(c, {i}, (i32)c.a[{names.index('uniformCount' if fn == 'glGetUniformIndices' else 'count')}])")
            htypes.append("const char* const*")
            slots += 2
        elif "*" in typ:
            size, probe = size_of(fn, var, typ, names)
            if typ.startswith("const"):
                m = re.match(r"(UNPACK|INDEX) (.*)", size)
                if m and m[1] == "UNPACK":
                    raw, size = "gl_unpack_buffer()", m[2]
                elif m:
                    raw, size = "!gl_client_indices()", f"(int64_t){m[2]} * gl_index_bytes(type)"
                else:
                    raw = None
                if raw:
                    sets.append(f"int raw_{var} = {raw};")
                    blobs.append((i, var, size, f"raw_{var}"))
                else:
                    blobs.append((i, var, size))
                hargs.append(f"c.in({i})")
                htypes.append("const void*")
            else:
                outs.append((i, var, size, probe))
                hargs.append(f"c.out({i}, {probe})")
                htypes.append("void*")
            slots += 2
        else:
            sets.append(f"a[{i}] = " + (f"gl_float({var})" if typ == "GLfloat" else f"(uint64_t)(uintptr_t){var}" if typ == "GLsync" else f"(uint64_t){var}") + ";")
            hargs.append(f"c.f({i})" if typ == "GLfloat" else f"({HOST[typ]})c.a[{i}]")
            htypes.append(HOST[typ])
            slots += 1
    r = ret.replace("const ", "").strip()
    pointer = "*" in r
    sync = bool(outs) or ret != "void" or fn == "glFinish"
    linkage = "static " if fn in own else "GL "
    name = "fwd_" + fn if fn in own else fn
    body = [f"uint64_t a[{max(slots, 1)}] = {{0}};"] + sets
    body.append(f"GlBlob b[{max(len(blobs), 1)}] = {{{', '.join('{%d, %s, (uint64_t)(%s), %s}' % (b[0], b[1], b[2], b[3] if len(b) > 3 else 0) for b in blobs) or '{0}'}}};")
    if outs:
        body.append(f"GlOut o[{len(outs)}] = {{{', '.join('{%d, %s, (uint64_t)(%s)}' % (i, v, s) for i, v, s, _ in outs)}}};")
    call = f"gl_put(GLF_{fn}, a, {slots}, b, {len(blobs)}, {'o' if outs else 'NULL'}, {len(outs)}, {int(sync)})"
    free = " free(strs);" if any("*const*" in t for t, _ in ps) else ""
    if ret == "void":
        body.append(call + ";" + free)
    else:
        body.append(f"uint64_t r = {call};{free} return ({ret})(uintptr_t)r;")
    if not pointer:  # strings are asked for by hand
        guest.append(f"{linkage}{ret} {name}({params}) {{ {' '.join(body)} }}")
    c = f"(({HOST.get(r, 'const void*')}(*)({', '.join(htypes)}))g_gl[{k}])({', '.join(hargs)})"
    host.append(f"case {k}: " + (f"{c};" if ret == "void" else f"c.ret = (u64){c};") + f" break; // {fn}")

with open(guest_out, "w", newline="\n", encoding="utf8") as f:
    f.write("// Written by gen_gl.py.\nenum {\n" + "".join(f"    GLF_{n} = {i},\n" for i, n in enumerate(names_out)) + "};\n")
    f.write("\n".join(guest) + "\n")
    f.write("static const struct { const char *name; void *f; } gl_functions[] = {\n" + "".join(f'    {{"{n}", (void *){n}}},\n' for n in table) + "};\n")
with open(host_out, "w", newline="\n", encoding="utf8") as f:
    f.write("// Written by gen_gl.py.\nstatic const char* const gl_names[] = {\n" + "".join(f'    "{n}",\n' for n in names_out) + "};\n")
    f.write(f"static const int GL_FUNCTIONS = {len(names_out)};\nstatic void* g_gl[GL_FUNCTIONS];\n")
    f.write("static bool gl_forward(GlCall& c) {\n    switch (c.fn) {\n    " + "\n    ".join(host) + "\n    default: return false;\n    }\n    return true;\n}\n")
print(len(names_out), "functions")
