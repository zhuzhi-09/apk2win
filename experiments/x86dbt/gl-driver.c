// Android's EGL and OpenGL ES driver (libGLES_x86dbt.so) for guests of dbt.exe. It draws nothing:
// commands go to the display helper, which has a graphics card (linux_gl.inc, gl-protocol.h). Most
// functions are written by gen_gl.py; here are those where the guest has to know what it did before
// (pointers that may be offsets, mapped buffers), and EGL with Android's windows and buffers.
//
// Buffers stay on the card. A sync file is signalled when it is made: the helper has done all
// commands by then, and it uses one card in the order in which they came.
#define GL_GLEXT_PROTOTYPES
#define EGL_EGLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "gl-protocol.h"

#define GL __attribute__((visibility("default")))
#define OWN(ret, name, ...) GL ret name(__VA_ARGS__)
#define LOG(...) __android_log_print(ANDROID_LOG_WARN, "x86dbt-gl", __VA_ARGS__)

// From libnativewindow, for drivers.
struct ANativeWindowBuffer;
typedef struct ANativeWindow ANativeWindow;
typedef struct { int version, fds, ints; int data[]; } NativeHandle;
const NativeHandle *AHardwareBuffer_getNativeHandle(const AHardwareBuffer *);
AHardwareBuffer *ANativeWindowBuffer_getHardwareBuffer(struct ANativeWindowBuffer *);
int ANativeWindow_dequeueBuffer(ANativeWindow *, struct ANativeWindowBuffer **, int *);
int ANativeWindow_queueBuffer(ANativeWindow *, struct ANativeWindowBuffer *, int);
int ANativeWindow_cancelBuffer(ANativeWindow *, struct ANativeWindowBuffer *, int);
int ANativeWindow_setUsage(ANativeWindow *, uint64_t);
int ANativeWindow_setSwapInterval(ANativeWindow *, int);
int ANativeWindow_setBuffersTimestamp(ANativeWindow *, int64_t);
int32_t ANativeWindow_getWidth(ANativeWindow *);
int32_t ANativeWindow_getHeight(ANativeWindow *);
void ANativeWindow_acquire(ANativeWindow *);
void ANativeWindow_release(ANativeWindow *);
int AHardwareBuffer_getId(const AHardwareBuffer *, uint64_t *);
#define YUV(f) ((f) == 0x23 || (f) == 0x32315659 || (f) == 0x11) // YCbCr_420_888, YV12, NV21: pictures of videos

// ---- What the driver remembers ----
typedef struct { const void *ptr; int size, stride, divisor; unsigned type; char norm, integer, client, enabled; } Attrib;
typedef struct { int align, row, skip_rows, skip_pixels, height, skip_images; } Store;
typedef struct { unsigned target, access; int64_t off, len; void *p; } Map;
typedef struct {
    uint64_t host;
    int version;
    unsigned array, element0, pack, unpack, vao; // bound; element0: of vertex array 0
    Store up, pk;
    Attrib at[16];                               // of vertex array 0, the only one that may use memory of the client
    Map maps[8];
} Context;
typedef struct { uint64_t ahb, id; uint64_t frame; } Slot;
typedef struct {
    ANativeWindow *win;                          // NULL: a pbuffer
    uint64_t host, frame, buf_id;
    int config, width, height, interval, sized, kept; // kept: the last picture is still there
    int64_t time;
    Slot slots[16];
} Surface;
typedef struct {
    GlRing *ring;
    unsigned head, seq;                          // written so far; replies expected
    Context *ctx;
    Surface *draw, *read;
    EGLint error;
} Thread;
static Context no_context = {.up = {4}, .pk = {4}};
static __thread Thread thr;
static pthread_key_t at_exit;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static Context *C(void) { return thr.ctx ? thr.ctx : &no_context; }

// ---- Commands ----
typedef struct { int slot; const void *p; uint64_t len; int raw; } GlBlob;
typedef struct { int slot; void *p; uint64_t len; } GlOut;

static void leave(void *);
static void make_key(void) { pthread_key_create(&at_exit, leave); }
static GlRing *ring(void) {
    if (thr.ring) return thr.ring;
    long r = syscall(0x774B);
    if (r < 0 || !r) return NULL;
    pthread_once(&once, make_key);
    pthread_setspecific(at_exit, (void *)r);
    thr.head = thr.seq = 0;
    return thr.ring = (GlRing *)r;
}
static void publish(GlRing *r) {
    if (r->head == thr.head) return;
    __atomic_store_n(&r->head, thr.head, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&r->sleeping, __ATOMIC_SEQ_CST)) syscall(0x774C, r, 0);
}
static void leave(void *p) { // the thread ends
    GlRing *r = p;
    if (thr.ring != r) return;
    if (!r->dead) {
        unsigned at = thr.head % GL_RING; // there is always room for two words, see room()
        ((unsigned *)(r->data + at))[0] = GLC_BYE; ((unsigned *)(r->data + at))[1] = 8;
        thr.head += 8;
        publish(r);
    }
    thr.ring = NULL;
    syscall(0x774E, r);
}
static int room(GlRing *r, unsigned bytes) { // waits until so much fits, and 16 bytes more
    for (int i = 0; GL_RING - (thr.head - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE)) < bytes + 16; i++) {
        if (r->dead) return 0;
        publish(r);
        if (i < 200) __builtin_ia32_pause(); else sched_yield();
    }
    return 1;
}
static void touch(const void *p, uint64_t n, int write) { // so that the helper finds the memory there
    volatile char *c = (volatile char *)p;
    for (uint64_t i = 0; i < n; i += 4096) if (write) c[i] = c[i]; else (void)c[i];
    if (n) { if (write) c[n - 1] = c[n - 1]; else (void)c[n - 1]; }
}
static uint64_t gl_put(unsigned fn, uint64_t *a, int slots, const GlBlob *b, int nb, const GlOut *o, int no, int sync) {
    GlRing *r = ring();
    if (!r || r->dead) return 0;
    uint64_t size = 8 + (uint64_t)slots * 8;
    for (int i = 0; i < nb; i++) {
        uint64_t *s = a + b[i].slot, len = b[i].len;
        if (b[i].raw) { s[0] = (uint64_t)b[i].p; s[1] = GL_RAW; continue; }
        if (!b[i].p) { s[0] = s[1] = 0; continue; }
        if (len > GL_BIG) { s[0] = (uint64_t)b[i].p; s[1] = len | GL_REMOTE; touch(b[i].p, len, 0); sync = 1; continue; }
        s[0] = size; s[1] = len | GL_INLINE;
        size += (len + 7) & ~7ull;
    }
    for (int i = 0; i < no; i++) {
        uint64_t *s = a + o[i].slot;
        s[0] = (uint64_t)o[i].p; s[1] = o[i].len;
        if (o[i].p && o[i].len > GL_BIG) { s[1] |= GL_REMOTE; touch(o[i].p, o[i].len, 1); }
    }
    unsigned at = thr.head % GL_RING;
    if (at + size > GL_RING) {
        if (!room(r, GL_RING - at)) return 0;
        ((unsigned *)(r->data + at))[0] = GL_SKIP; ((unsigned *)(r->data + at))[1] = GL_RING - at;
        thr.head += GL_RING - at;
        at = 0;
    }
    if (!room(r, (unsigned)size)) return 0;
    unsigned char *to = r->data + at;
    ((unsigned *)to)[0] = fn | (sync ? GL_SYNC : 0); ((unsigned *)to)[1] = (unsigned)size;
    memcpy(to + 8, a, (size_t)slots * 8);
    for (int i = 0; i < nb; i++) if (!b[i].raw && b[i].p && b[i].len <= GL_BIG) memcpy(to + a[b[i].slot], b[i].p, b[i].len);
    thr.head += (unsigned)size;
    if (!sync) { if (thr.head - r->head > 4096) publish(r); return 0; }
    unsigned want = ++thr.seq;
    publish(r);
    for (int i = 0; __atomic_load_n(&r->done, __ATOMIC_ACQUIRE) != want; i++) {
        if (i < 3000) { __builtin_ia32_pause(); continue; }
        __atomic_store_n(&r->waiting, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&r->done, __ATOMIC_SEQ_CST) != want && syscall(0x774C, r, 1) < 0) r->dead = 1; // the helper is gone
        r->waiting = 0;
        if (r->dead) return 0;
    }
    for (int i = 0, pos = 0; i < no; i++) {
        if (!o[i].p || a[o[i].slot + 1] & GL_REMOTE) continue;
        unsigned *h = (unsigned *)(r->reply + pos);
        memcpy(o[i].p, h + 2, h[0] < o[i].len || !o[i].len ? h[0] : o[i].len); // no length: as much as the function writes
        pos = (int)h[1];
    }
    return r->ret;
}
static uint64_t cmd(unsigned fn, int sync, int n, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    uint64_t a[4] = {a0, a1, a2, a3};
    return gl_put(fn, a, n, NULL, 0, NULL, 0, sync);
}
static uint64_t gl_float(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// ---- Lengths ----
static int pixel_bytes(unsigned format, unsigned type) {
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1: return 2;
    case GL_UNSIGNED_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_10F_11F_11F_REV: case GL_UNSIGNED_INT_5_9_9_9_REV: case GL_UNSIGNED_INT_24_8: return 4;
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV: return 8;
    }
    int n = 1, b = type == GL_UNSIGNED_BYTE || type == GL_BYTE ? 1 : type == GL_FLOAT || type == GL_UNSIGNED_INT || type == GL_INT ? 4 : 2;
    switch (format) {
    case GL_RGBA: case GL_RGBA_INTEGER: case GL_BGRA_EXT: n = 4; break;
    case GL_RGB: case GL_RGB_INTEGER: n = 3; break;
    case GL_RG: case GL_RG_INTEGER: case GL_LUMINANCE_ALPHA: n = 2; break;
    }
    return n * b;
}
static uint64_t row_bytes(const Store *s, int width, int bpp) { uint64_t n = (uint64_t)(s->row ? s->row : width) * bpp; return (n + s->align - 1) / s->align * s->align; }
static uint64_t image_bytes(const Store *s, int width, int height, int depth, int bpp) {
    if (width <= 0 || height <= 0 || depth <= 0) return 0;
    uint64_t row = row_bytes(s, width, bpp), image = row * (s->height ? s->height : height);
    return (uint64_t)(s->skip_images + depth - 1) * image + (uint64_t)(s->skip_rows + height - 1) * row + (uint64_t)(s->skip_pixels + width) * bpp;
}
static uint64_t gl_unpack_bytes(int w, int h, int d, unsigned format, unsigned type) {
    Store s = C()->up;
    if (d == 1) s.height = s.skip_images = 0;
    return image_bytes(&s, w, h, d, pixel_bytes(format, type));
}
static int gl_unpack_buffer(void) { return C()->unpack != 0; }
static int gl_client_indices(void) { return !C()->vao && !C()->element0; }
static int gl_index_bytes(unsigned type) { return type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4; }
static char *gl_join(int n, const char *const *s, uint64_t *len) {
    uint64_t all = 0;
    for (int i = 0; i < n; i++) all += strlen(s[i]) + 1;
    char *out = malloc(all + 1), *p = out;
    for (int i = 0; i < n; i++) { size_t k = strlen(s[i]) + 1; memcpy(p, s[i], k); p += k; }
    *len = all;
    return out;
}

#include "gl-driver.inc"

// ---- OpenGL ES ----
OWN(void, glBindBuffer, GLenum target, GLuint buffer) {
    Context *c = C();
    if (target == GL_ARRAY_BUFFER) c->array = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) { if (!c->vao) c->element0 = buffer; }
    else if (target == GL_PIXEL_PACK_BUFFER) c->pack = buffer;
    else if (target == GL_PIXEL_UNPACK_BUFFER) c->unpack = buffer;
    fwd_glBindBuffer(target, buffer);
}
OWN(void, glDeleteBuffers, GLsizei n, const GLuint *b) {
    Context *c = C();
    for (int i = 0; i < n; i++) if (b[i]) {
        if (c->array == b[i]) c->array = 0;
        if (c->element0 == b[i]) c->element0 = 0;
        if (c->pack == b[i]) c->pack = 0;
        if (c->unpack == b[i]) c->unpack = 0;
    }
    fwd_glDeleteBuffers(n, b);
}
OWN(void, glBindVertexArray, GLuint array) { C()->vao = array; fwd_glBindVertexArray(array); }
OWN(void, glDeleteVertexArrays, GLsizei n, const GLuint *a) {
    for (int i = 0; i < n; i++) if (a[i] && a[i] == C()->vao) C()->vao = 0;
    fwd_glDeleteVertexArrays(n, a);
}
OWN(void, glPixelStorei, GLenum name, GLint v) {
    Context *c = C();
    switch (name) {
    case GL_UNPACK_ALIGNMENT: c->up.align = v; break;
    case GL_UNPACK_ROW_LENGTH: c->up.row = v; break;
    case GL_UNPACK_SKIP_ROWS: c->up.skip_rows = v; break;
    case GL_UNPACK_SKIP_PIXELS: c->up.skip_pixels = v; break;
    case GL_UNPACK_IMAGE_HEIGHT: c->up.height = v; break;
    case GL_UNPACK_SKIP_IMAGES: c->up.skip_images = v; break;
    case GL_PACK_ALIGNMENT: c->pk.align = v; break;
    case GL_PACK_ROW_LENGTH: c->pk.row = v; break;
    case GL_PACK_SKIP_ROWS: c->pk.skip_rows = v; break;
    case GL_PACK_SKIP_PIXELS: c->pk.skip_pixels = v; break;
    }
    fwd_glPixelStorei(name, v);
}
static void attrib(GLuint i, int size, unsigned type, int norm, int stride, int integer, const void *p) {
    Context *c = C();
    if (type == 0x8D61) type = GL_HALF_FLOAT; // GL_HALF_FLOAT_OES, of an older extension: drivers take both, ANGLE does not. Minecraft has its positions so
    int client = !c->array && !c->vao && p;
    if (i < 16 && !c->vao) c->at[i] = (Attrib){p, size, stride, c->at[i].divisor, type, (char)norm, (char)integer, (char)client, c->at[i].enabled};
    if (client) return; // sent along with what is drawn
    uint64_t a[7] = {i, (uint64_t)size, type, (uint64_t)norm, (uint64_t)stride, (uint64_t)integer, (uint64_t)p};
    gl_put(GLC_ATTRIB, a, 7, NULL, 0, NULL, 0, 0);
}
OWN(void, glVertexAttribPointer, GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void *p) { attrib(i, size, type, norm, stride, 0, p); }
OWN(void, glVertexAttribIPointer, GLuint i, GLint size, GLenum type, GLsizei stride, const void *p) { attrib(i, size, type, 0, stride, 1, p); }
OWN(void, glGetVertexAttribPointerv, GLuint i, GLenum name, void **p) { (void)name; *p = i < 16 ? (void *)C()->at[i].ptr : NULL; }
OWN(void, glEnableVertexAttribArray, GLuint i) { if (i < 16 && !C()->vao) C()->at[i].enabled = 1; fwd_glEnableVertexAttribArray(i); }
OWN(void, glDisableVertexAttribArray, GLuint i) { if (i < 16 && !C()->vao) C()->at[i].enabled = 0; fwd_glDisableVertexAttribArray(i); }
OWN(void, glVertexAttribDivisor, GLuint i, GLuint d) { if (i < 16 && !C()->vao) C()->at[i].divisor = (int)d; fwd_glVertexAttribDivisor(i, d); }
static int uses_client_arrays(void) {
    Context *c = C();
    if (c->vao) return 0;
    for (int i = 0; i < 16; i++) if (c->at[i].enabled && c->at[i].client) return 1;
    return 0;
}
static void client_arrays(int64_t first, int64_t count, int instances) {
    Context *c = C();
    if (count <= 0 || !uses_client_arrays()) return;
    for (int i = 0; i < 16; i++) {
        Attrib *t = &c->at[i];
        if (!t->enabled || !t->client) continue;
        int packed = t->type == GL_INT_2_10_10_10_REV || t->type == GL_UNSIGNED_INT_2_10_10_10_REV;
        int el = packed ? 4 : t->size * (t->type == GL_BYTE || t->type == GL_UNSIGNED_BYTE ? 1 : t->type == GL_SHORT || t->type == GL_UNSIGNED_SHORT || t->type == GL_HALF_FLOAT ? 2 : 4);
        int stride = t->stride ? t->stride : el;
        int64_t from = t->divisor ? 0 : first, n = t->divisor ? (instances + t->divisor - 1) / t->divisor : count;
        uint64_t a[10] = {(uint64_t)i, (uint64_t)t->size, t->type, (uint64_t)t->norm, (uint64_t)t->stride, (uint64_t)t->integer, (uint64_t)(from * stride), c->array};
        GlBlob b = {8, (const char *)t->ptr + from * stride, (uint64_t)((n - 1) * stride + el), 0};
        gl_put(GLC_ATTRIB_DATA, a, 10, &b, 1, NULL, 0, 0);
    }
}
static void client_arrays_indexed(GLsizei count, GLenum type, const void *p, int instances) {
    if (count <= 0 || !uses_client_arrays()) return;
    void *copy = NULL;
    if (!gl_client_indices()) { // they are in a buffer: look
        uint64_t n = (uint64_t)count * gl_index_bytes(type), a[5] = {GL_ELEMENT_ARRAY_BUFFER, (uint64_t)p, n};
        copy = calloc(1, n);
        GlOut o = {3, copy, n};
        gl_put(GLC_READ_BUFFER, a, 5, NULL, 0, &o, 1, 1);
        p = copy;
    }
    uint32_t lo = ~0u, hi = 0;
    for (GLsizei i = 0; i < count; i++) {
        uint32_t v = type == GL_UNSIGNED_BYTE ? ((const uint8_t *)p)[i] : type == GL_UNSIGNED_SHORT ? ((const uint16_t *)p)[i] : ((const uint32_t *)p)[i];
        if (v == (type == GL_UNSIGNED_BYTE ? 0xFF : type == GL_UNSIGNED_SHORT ? 0xFFFF : ~0u)) continue; // may be a restart
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    free(copy);
    if (lo <= hi) client_arrays(lo, (int64_t)hi - lo + 1, instances);
}
OWN(void, glDrawArrays, GLenum mode, GLint first, GLsizei count) { client_arrays(first, count, 1); fwd_glDrawArrays(mode, first, count); }
OWN(void, glDrawArraysInstanced, GLenum mode, GLint first, GLsizei count, GLsizei n) { client_arrays(first, count, n); fwd_glDrawArraysInstanced(mode, first, count, n); }
OWN(void, glDrawElements, GLenum mode, GLsizei count, GLenum type, const void *p) { client_arrays_indexed(count, type, p, 1); fwd_glDrawElements(mode, count, type, p); }
OWN(void, glDrawElementsInstanced, GLenum mode, GLsizei count, GLenum type, const void *p, GLsizei n) { client_arrays_indexed(count, type, p, n); fwd_glDrawElementsInstanced(mode, count, type, p, n); }
OWN(void, glDrawRangeElements, GLenum mode, GLuint lo, GLuint hi, GLsizei count, GLenum type, const void *p) { client_arrays(lo, (int64_t)hi - lo + 1, 1); fwd_glDrawRangeElements(mode, lo, hi, count, type, p); }

static Map *mapping(GLenum target) { Context *c = C(); for (int i = 0; i < 8; i++) if (c->maps[i].p && c->maps[i].target == target) return &c->maps[i]; return NULL; }
OWN(void *, glMapBufferRange, GLenum target, GLintptr off, GLsizeiptr len, GLbitfield access) {
    Context *c = C();
    Map *m = NULL;
    for (int i = 0; i < 8; i++) if (!c->maps[i].p) m = &c->maps[i];
    if (!m || len <= 0 || mapping(target)) return NULL;
    void *p = malloc((size_t)len);
    if (!p) return NULL;
    if (access & GL_MAP_READ_BIT || !(access & (GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT))) {
        uint64_t a[5] = {target, (uint64_t)off, (uint64_t)len};
        GlOut o = {3, p, (uint64_t)len};
        if (!gl_put(GLC_READ_BUFFER, a, 5, NULL, 0, &o, 1, 1)) { free(p); return NULL; }
    }
    *m = (Map){target, access, off, len, p};
    return p;
}
static void write_back(Map *m, int64_t off, int64_t len) {
    uint64_t a[6] = {m->target, (uint64_t)(m->off + off), (uint64_t)len, m->access};
    GlBlob b = {4, (char *)m->p + off, (uint64_t)len, 0};
    gl_put(GLC_WRITE_BUFFER, a, 6, &b, 1, NULL, 0, 0);
}
OWN(void, glFlushMappedBufferRange, GLenum target, GLintptr off, GLsizeiptr len) { Map *m = mapping(target); if (m && off >= 0 && len > 0 && off + len <= m->len) write_back(m, off, len); }
OWN(GLboolean, glUnmapBuffer, GLenum target) {
    Map *m = mapping(target);
    if (!m) return GL_FALSE;
    if (m->access & GL_MAP_WRITE_BIT && !(m->access & GL_MAP_FLUSH_EXPLICIT_BIT)) write_back(m, 0, m->len);
    free(m->p);
    m->p = NULL;
    return GL_TRUE;
}
OWN(void, glGetBufferPointerv, GLenum target, GLenum name, void **p) { (void)name; Map *m = mapping(target); *p = m ? m->p : NULL; }

OWN(void, glReadPixels, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *p) {
    Context *c = C();
    uint64_t a[9] = {(uint64_t)x, (uint64_t)y, (uint64_t)w, (uint64_t)h, format, type, (uint64_t)p};
    if (c->pack) { gl_put(GLC_READ_PIXELS, a, 9, NULL, 0, NULL, 0, 0); return; }
    int bpp = pixel_bytes(format, type);
    uint64_t n = image_bytes(&c->pk, w, h, 1, bpp), row = row_bytes(&c->pk, w, bpp);
    if (!n) return;
    int gaps = row != (uint64_t)w * bpp || c->pk.skip_rows || c->pk.skip_pixels; // what lies between belongs to the program
    char *to = gaps ? malloc(n) : p;
    a[6] = 0;
    GlOut o = {7, to, n};
    gl_put(GLC_READ_PIXELS, a, 9, NULL, 0, &o, 1, 1);
    if (!gaps) return;
    uint64_t at = c->pk.skip_rows * row + (uint64_t)c->pk.skip_pixels * bpp;
    for (int i = 0; i < h; i++, at += row) memcpy((char *)p + at, to + at, (size_t)w * bpp);
    free(to);
}
OWN(void, glShaderSource, GLuint shader, GLsizei n, const GLchar *const *s, const GLint *len) {
    size_t all = 0;
    for (int i = 0; i < n; i++) all += len && len[i] >= 0 ? (size_t)len[i] : strlen(s[i]);
    char *one = malloc(all + 1), *p = one;
    for (int i = 0; i < n; i++) { size_t k = len && len[i] >= 0 ? (size_t)len[i] : strlen(s[i]); memcpy(p, s[i], k); p += k; }
    *p = 0;
    const GLchar *all_of_it = one;
    fwd_glShaderSource(shader, 1, &all_of_it, NULL);
    free(one);
}
OWN(void, glFlush, void) { fwd_glFlush(); if (thr.ring) publish(thr.ring); }
OWN(GLsync, glFenceSync, GLenum condition, GLbitfield flags) { return fwd_glFenceSync(condition, flags); }

// Extensions of the host that need no function, or one that is here.
static const char known[] =
    " GL_ARM_rgba8 GL_EXT_EGL_image_external_wrap_modes GL_EXT_blend_minmax GL_EXT_color_buffer_float GL_EXT_color_buffer_half_float GL_EXT_conservative_depth GL_EXT_debug_marker"
    " GL_EXT_discard_framebuffer GL_EXT_float_blend GL_EXT_frag_depth GL_EXT_map_buffer_range GL_EXT_read_format_bgra GL_EXT_render_snorm GL_EXT_sRGB GL_EXT_shader_texture_lod"
    " GL_EXT_texture_compression_bptc GL_EXT_texture_compression_dxt1 GL_EXT_texture_compression_rgtc GL_EXT_texture_compression_s3tc_srgb GL_EXT_texture_filter_anisotropic"
    " GL_EXT_texture_format_BGRA8888 GL_EXT_texture_mirror_clamp_to_edge GL_EXT_texture_norm16 GL_EXT_texture_rg GL_EXT_texture_storage GL_EXT_texture_type_2_10_10_10_REV"
    " GL_EXT_unpack_subimage GL_NV_pack_subimage GL_NV_pixel_buffer_object GL_OES_EGL_image GL_OES_EGL_image_external GL_OES_EGL_image_external_essl3"
    " GL_OES_compressed_EAC_R11_signed_texture GL_OES_compressed_EAC_R11_unsigned_texture GL_OES_compressed_EAC_RG11_signed_texture GL_OES_compressed_EAC_RG11_unsigned_texture"
    " GL_OES_compressed_ETC1_RGB8_texture GL_OES_compressed_ETC2_RGB8_texture GL_OES_compressed_ETC2_RGBA8_texture GL_OES_compressed_ETC2_punchthroughA_RGBA8_texture"
    " GL_OES_compressed_ETC2_punchthroughA_sRGB8_alpha_texture GL_OES_compressed_ETC2_sRGB8_alpha8_texture GL_OES_compressed_ETC2_sRGB8_texture GL_OES_depth24 GL_OES_depth32"
    " GL_OES_element_index_uint GL_OES_fbo_render_mipmap GL_OES_get_program_binary GL_OES_packed_depth_stencil GL_OES_required_internalformat GL_OES_rgb8_rgba8 GL_OES_sample_variables"
    " GL_OES_shader_multisample_interpolation GL_OES_standard_derivatives GL_OES_surfaceless_context GL_OES_texture_float GL_OES_texture_float_linear GL_OES_texture_half_float"
    " GL_OES_texture_half_float_linear GL_OES_texture_npot GL_OES_texture_stencil8 GL_OES_vertex_array_object GL_KHR_texture_compression_astc_ldr ";
static pthread_mutex_t strings_mu = PTHREAD_MUTEX_INITIALIZER;
static char *strings[2][5]; // by version of the context; the last: the extensions
static char *ext_list[2][128];
static int ext_count[2];
static const char *string(GLenum name) {
    int v = C()->version >= 3, i = name == GL_VENDOR ? 0 : name == GL_RENDERER ? 1 : name == GL_VERSION ? 2 : name == GL_SHADING_LANGUAGE_VERSION ? 3 : name == GL_EXTENSIONS ? 4 : -1;
    if (i < 0 || !thr.ctx) return NULL;
    pthread_mutex_lock(&strings_mu);
    if (!strings[v][i]) {
        char *s = calloc(1, GL_BIG);
        uint64_t a[3] = {name};
        GlOut o = {1, s, GL_BIG - 1};
        gl_put(GLC_STRING, a, 3, NULL, 0, &o, 1, 1);
        if (i == 4) { // only what can be passed on
            char *in = s, *out = calloc(1, strlen(s) + 2), *to = out, *save, word[128];
            for (char *t = strtok_r(in, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
                size_t n = strlen(t);
                if (n > 120 || ext_count[v] >= 128) continue;
                word[0] = ' '; memcpy(word + 1, t, n); word[n + 1] = ' '; word[n + 2] = 0;
                if (!strstr(known, word)) continue;
                ext_list[v][ext_count[v]++] = strdup(t);
                memcpy(to, word + 1, n + 1); to += n + 1;
            }
            free(s);
            s = out;
        }
        strings[v][i] = s;
    }
    pthread_mutex_unlock(&strings_mu);
    return strings[v][i];
}
OWN(const GLubyte *, glGetString, GLenum name) { return (const GLubyte *)string(name); }
OWN(const GLubyte *, glGetStringi, GLenum name, GLuint i) { if (name != GL_EXTENSIONS || !string(name)) return NULL; int v = C()->version >= 3; return (int)i < ext_count[v] ? (const GLubyte *)ext_list[v][i] : NULL; }
OWN(void, glGetIntegerv, GLenum name, GLint *p) {
    if (name == GL_NUM_EXTENSIONS) { string(GL_EXTENSIONS); *p = ext_count[C()->version >= 3]; return; }
    fwd_glGetIntegerv(name, p);
}
GL void glInsertEventMarkerEXT(GLsizei n, const GLchar *s) { (void)n; (void)s; }
GL void glPushGroupMarkerEXT(GLsizei n, const GLchar *s) { (void)n; (void)s; }
GL void glPopGroupMarkerEXT(void) {}

// ---- EGL ----
#define DISPLAY ((EGLDisplay)1)
typedef struct { int r, g, b, a, depth, stencil, visual, floats, samples; } Config;
static const Config configs[] = {
    {8, 8, 8, 8, 0, 0, 1, 0}, {8, 8, 8, 8, 24, 8, 1, 0}, {8, 8, 8, 0, 0, 0, 2, 0}, {8, 8, 8, 0, 24, 8, 2, 0},
    {5, 6, 5, 0, 0, 0, 4, 0}, {5, 6, 5, 0, 24, 8, 4, 0}, {10, 10, 10, 2, 0, 0, 0x2B, 0}, {16, 16, 16, 16, 0, 0, 0x16, 1},
    {8, 8, 8, 8, 24, 8, 1, 0, 4}, {8, 8, 8, 0, 24, 8, 2, 0, 4}, {5, 6, 5, 0, 24, 8, 4, 0, 4}, // last: only for those who ask for samples
};
#define CONFIGS ((int)(sizeof configs / sizeof *configs))
typedef struct { uint64_t id, host; } Image; // of a graphics buffer, or of the helper
typedef struct { int type; } Sync;

static EGLBoolean fail(EGLint e) { thr.error = e; return EGL_FALSE; }
static void *null(EGLint e) { thr.error = e; return NULL; }
static EGLBoolean fine(void) { thr.error = EGL_SUCCESS; return EGL_TRUE; }
GL EGLint eglGetError(void) { EGLint e = thr.error ? thr.error : EGL_SUCCESS; thr.error = EGL_SUCCESS; return e; }
GL EGLDisplay eglGetDisplay(EGLNativeDisplayType d) { return d == EGL_DEFAULT_DISPLAY ? DISPLAY : NULL; }
GL EGLDisplay eglGetPlatformDisplay(EGLenum p, void *d, const EGLAttrib *a) { (void)p; (void)a; return d == EGL_DEFAULT_DISPLAY ? DISPLAY : NULL; }
GL EGLBoolean eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor) {
    (void)d;
    if (!ring()) { LOG("no display helper with a graphics card"); return fail(EGL_NOT_INITIALIZED); }
    if (major) *major = 1;
    if (minor) *minor = 5;
    return fine();
}
GL EGLBoolean eglTerminate(EGLDisplay d) { (void)d; return fine(); }
GL const char *eglQueryString(EGLDisplay d, EGLint name) {
    (void)d;
    thr.error = EGL_SUCCESS;
    switch (name) {
    case EGL_VENDOR: return "x86dbt";
    case EGL_VERSION: return "1.5 x86dbt";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    case EGL_EXTENSIONS:
        return "EGL_KHR_image EGL_KHR_image_base EGL_KHR_gl_texture_2D_image EGL_ANDROID_image_native_buffer EGL_KHR_fence_sync EGL_KHR_wait_sync EGL_ANDROID_native_fence_sync "
               "EGL_ANDROID_recordable EGL_ANDROID_framebuffer_target EGL_KHR_create_context EGL_KHR_surfaceless_context EGL_KHR_no_config_context EGL_EXT_buffer_age "
               "EGL_KHR_swap_buffers_with_damage EGL_ANDROID_presentation_time EGL_EXT_pixel_format_float ";
    }
    return null(EGL_BAD_PARAMETER);
}
static EGLint config_value(int i, EGLint name, int *ok) {
    const Config *c = &configs[i];
    *ok = 1;
    switch (name) {
    case EGL_BUFFER_SIZE: return c->r + c->g + c->b + c->a;
    case EGL_RED_SIZE: return c->r;
    case EGL_GREEN_SIZE: return c->g;
    case EGL_BLUE_SIZE: return c->b;
    case EGL_ALPHA_SIZE: return c->a;
    case EGL_DEPTH_SIZE: return c->depth;
    case EGL_STENCIL_SIZE: return c->stencil;
    case EGL_CONFIG_ID: return i + 1;
    case EGL_NATIVE_VISUAL_ID: return c->visual;
    case EGL_CONFIG_CAVEAT: case EGL_TRANSPARENT_TYPE: return EGL_NONE;
    case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: return 4096;
    case EGL_MAX_PBUFFER_PIXELS: return 4096 * 4096;
    case EGL_NATIVE_RENDERABLE: case EGL_RECORDABLE_ANDROID: case EGL_FRAMEBUFFER_TARGET_ANDROID: return EGL_TRUE;
    case EGL_SURFACE_TYPE: return EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
    case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT: return EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT;
    case EGL_COLOR_BUFFER_TYPE: return EGL_RGB_BUFFER;
    case EGL_COLOR_COMPONENT_TYPE_EXT: return c->floats ? EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT : EGL_COLOR_COMPONENT_TYPE_FIXED_EXT;
    case EGL_MAX_SWAP_INTERVAL: return 1;
    case EGL_SAMPLES: return c->samples;
    case EGL_SAMPLE_BUFFERS: return c->samples > 0;
    case EGL_LEVEL: case EGL_NATIVE_VISUAL_TYPE: case EGL_BIND_TO_TEXTURE_RGB: case EGL_BIND_TO_TEXTURE_RGBA: case EGL_MIN_SWAP_INTERVAL:
    case EGL_LUMINANCE_SIZE: case EGL_ALPHA_MASK_SIZE: case EGL_TRANSPARENT_RED_VALUE: case EGL_TRANSPARENT_GREEN_VALUE: case EGL_TRANSPARENT_BLUE_VALUE: return 0;
    }
    *ok = 0;
    return 0;
}
static int config_index(EGLConfig c) { int i = (int)(uintptr_t)c - 1; return i >= 0 && i < CONFIGS ? i : -1; }
GL EGLBoolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint name, EGLint *v) {
    (void)d;
    int i = config_index(c), ok;
    if (i < 0) return fail(EGL_BAD_CONFIG);
    EGLint x = config_value(i, name, &ok);
    if (!ok) return fail(EGL_BAD_ATTRIBUTE);
    *v = x;
    return fine();
}
GL EGLBoolean eglGetConfigs(EGLDisplay d, EGLConfig *out, EGLint room_for, EGLint *n) {
    (void)d;
    int k = 0;
    for (; k < CONFIGS && (!out || k < room_for); k++) if (out) out[k] = (EGLConfig)(uintptr_t)(k + 1);
    *n = k;
    return fine();
}
GL EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *want, EGLConfig *out, EGLint room_for, EGLint *n) {
    (void)d;
    int k = 0;
    for (int i = 0; i < CONFIGS; i++) {
        int good = 1, floats = 0;
        for (const EGLint *w = want; w && *w != EGL_NONE; w += 2) {
            if (w[0] == EGL_COLOR_COMPONENT_TYPE_EXT) floats = w[1] == EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT;
            if (w[1] == EGL_DONT_CARE || w[0] == EGL_MATCH_NATIVE_PIXMAP) continue;
            int ok;
            EGLint v = config_value(i, w[0], &ok);
            if (!ok) return fail(EGL_BAD_ATTRIBUTE);
            switch (w[0]) {
            case EGL_SURFACE_TYPE: case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT: good &= (v & w[1]) == w[1]; break;
            case EGL_BUFFER_SIZE: case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE: case EGL_ALPHA_SIZE: case EGL_DEPTH_SIZE: case EGL_STENCIL_SIZE: case EGL_SAMPLES:
            case EGL_SAMPLE_BUFFERS: case EGL_LUMINANCE_SIZE: case EGL_ALPHA_MASK_SIZE: good &= v >= w[1]; break;
            case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: case EGL_MAX_PBUFFER_PIXELS: case EGL_NATIVE_VISUAL_ID: break;
            default: good &= v == w[1];
            }
        }
        if (!good || floats != configs[i].floats) continue;
        if (out) { if (k >= room_for) break; out[k] = (EGLConfig)(uintptr_t)(i + 1); }
        k++;
    }
    *n = k;
    return fine();
}
GL EGLBoolean eglBindAPI(EGLenum api) { return api == EGL_OPENGL_ES_API ? fine() : fail(EGL_BAD_PARAMETER); }
GL EGLenum eglQueryAPI(void) { return EGL_OPENGL_ES_API; }

GL EGLContext eglCreateContext(EGLDisplay d, EGLConfig cfg, EGLContext share, const EGLint *a) {
    (void)d; (void)cfg;
    int version = 1, minor = 0;
    for (; a && *a != EGL_NONE; a += 2) {
        if (a[0] == EGL_CONTEXT_CLIENT_VERSION) version = a[1];
        else if (a[0] == EGL_CONTEXT_MINOR_VERSION_KHR) minor = a[1];
    }
    if (version < 2 || version > 3 || (version == 3 && minor)) return null(EGL_BAD_MATCH);
    uint64_t h = cmd(GLC_CREATE_CONTEXT, 1, 2, share ? ((Context *)share)->host : 0, (uint64_t)version, 0, 0);
    if (!h) return null(EGL_BAD_ALLOC);
    Context *c = calloc(1, sizeof *c);
    c->host = h; c->version = version;
    c->up.align = c->pk.align = 4;
    fine();
    return c;
}
GL EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext x) {
    (void)d;
    Context *c = x;
    if (!c) return fail(EGL_BAD_CONTEXT);
    cmd(GLC_DESTROY_CONTEXT, 1, 1, c->host, 0, 0, 0);
    if (thr.ctx != c) free(c); // else it lives on until another is current; a small leak
    return fine();
}
GL EGLBoolean eglQueryContext(EGLDisplay d, EGLContext x, EGLint name, EGLint *v) {
    (void)d;
    Context *c = x;
    switch (name) {
    case EGL_CONFIG_ID: *v = 1; return fine();
    case EGL_CONTEXT_CLIENT_TYPE: *v = EGL_OPENGL_ES_API; return fine();
    case EGL_CONTEXT_CLIENT_VERSION: *v = c->version; return fine();
    case EGL_RENDER_BUFFER: *v = EGL_BACK_BUFFER; return fine();
    }
    return fail(EGL_BAD_ATTRIBUTE);
}

// Makes a buffer known to the helper. 0: that did not work.
static uint64_t import(const AHardwareBuffer *ahb) {
    const NativeHandle *h = ahb ? AHardwareBuffer_getNativeHandle(ahb) : NULL;
    GlShare s;
    if (!h || h->fds < 1 || !ring() || syscall(0x774D, h->data[0], &s)) return 0;
    AHardwareBuffer_Desc q;
    AHardwareBuffer_describe(ahb, &q);
    uint64_t a[13] = {s.id, s.handle, s.size, q.width, q.height, q.stride, q.format, q.usage};
    AHardwareBuffer_Planes p;
    if (YUV(q.format) && !AHardwareBuffer_lockPlanes((AHardwareBuffer *)ahb, q.usage & 0xFF, -1, NULL, &p)) { // where its planes are
        char *y = p.planes[0].data;
        if (p.planeCount == 3) {
            a[8] = (uint64_t)((char *)p.planes[1].data - y); a[9] = (uint64_t)((char *)p.planes[2].data - y);
            a[10] = p.planes[0].rowStride; a[11] = p.planes[1].rowStride; a[12] = p.planes[1].pixelStride;
        }
        AHardwareBuffer_unlock((AHardwareBuffer *)ahb, NULL);
    }
    return gl_put(GLC_IMPORT, a, 13, NULL, 0, NULL, 0, 1) ? s.id : 0;
}
static void wait_fd(int fd) { // and close it
    if (fd < 0) return;
    struct pollfd p = {fd, POLLIN, 0};
    while (poll(&p, 1, 3000) < 0) {}
    close(fd);
}
// The helper has a picture for every window and copies it into a buffer of the window when it is
// done. So a buffer is only asked for then: a program that had to wait for one at the start of a
// frame would only get half as many done.
static int resize(Surface *s) { // to the size that the window has now
    if (!s->win) return 1;
    int w = ANativeWindow_getWidth(s->win), h = ANativeWindow_getHeight(s->win);
    if (w <= 0 || h <= 0) return 0;
    if (s->sized && s->width == w && s->height == h) return 1;
    if (!cmd(GLC_SURFACE_SIZE, 1, 3, s->host, (uint64_t)w, (uint64_t)h, 0)) return 0;
    s->width = w; s->height = h; s->sized = 1; s->kept = 0;
    return 1;
}
static struct ANativeWindowBuffer *dequeue(Surface *s) { // the next buffer of the window, made known to the helper
    struct ANativeWindowBuffer *b = NULL;
    int fence = -1;
    if (ANativeWindow_dequeueBuffer(s->win, &b, &fence) || !b) return NULL;
    wait_fd(fence);
    AHardwareBuffer *ahb = ANativeWindowBuffer_getHardwareBuffer(b);
    uint64_t id = 0;
    AHardwareBuffer_getId(ahb, &id);
    Slot *at = NULL, *old = &s->slots[0];
    for (int i = 0; i < 16; i++) {
        Slot *k = &s->slots[i];
        if (k->id && k->ahb == id) { at = k; continue; }
        if (k->id && k->frame + 12 < s->frame) { cmd(GLC_SURFACE_FORGET, 0, 2, s->host, k->id, 0, 0); k->id = 0; } // no longer used by the window
        if (!k->id || (old->id && k->frame < old->frame)) old = k;
    }
    if (!at) {
        at = old;
        if (at->id) cmd(GLC_SURFACE_FORGET, 0, 2, s->host, at->id, 0, 0);
        *at = (Slot){id, import(ahb), 0};
        if (at->id) cmd(GLC_SURFACE_BUFFER, 0, 2, s->host, at->id, 0, 0);
    }
    at->frame = s->frame;
    s->buf_id = at->id;
    return b;
}
static EGLSurface surface(EGLConfig cfg, ANativeWindow *win, int w, int h) {
    int i = config_index(cfg);
    if (i < 0) return null(EGL_BAD_CONFIG);
    uint64_t host = cmd(GLC_CREATE_SURFACE, 1, 3, win ? 0 : (uint64_t)w, win ? 0 : (uint64_t)h, configs[i].samples ? 2 : configs[i].depth > 0, 0);
    if (!host) return null(EGL_BAD_ALLOC);
    Surface *s = calloc(1, sizeof *s);
    s->win = win; s->host = host; s->config = i; s->width = w; s->height = h; s->interval = 1; s->frame = 1; s->time = -1;
    fine();
    return s;
}
GL EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig cfg, EGLNativeWindowType win, const EGLint *a) {
    (void)d; (void)a;
    if (!win) return null(EGL_BAD_NATIVE_WINDOW);
    ANativeWindow_setUsage(win, AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT);
    EGLSurface s = surface(cfg, win, ANativeWindow_getWidth(win), ANativeWindow_getHeight(win));
    if (s) ANativeWindow_acquire(win);
    return s;
}
GL EGLSurface eglCreatePlatformWindowSurface(EGLDisplay d, EGLConfig c, void *win, const EGLAttrib *a) { (void)a; return eglCreateWindowSurface(d, c, win, NULL); }
GL EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig cfg, const EGLint *a) {
    (void)d;
    int w = 1, h = 1;
    for (; a && *a != EGL_NONE; a += 2) { if (a[0] == EGL_WIDTH && a[1] > 0) w = a[1]; if (a[0] == EGL_HEIGHT && a[1] > 0) h = a[1]; }
    return surface(cfg, NULL, w, h);
}
GL EGLSurface eglCreatePixmapSurface(EGLDisplay d, EGLConfig c, EGLNativePixmapType p, const EGLint *a) { (void)d; (void)c; (void)p; (void)a; return null(EGL_BAD_NATIVE_PIXMAP); }
static int make_current(Context *c, Surface *draw, Surface *read) {
    if (draw && !resize(draw)) return 0;
    if (read && read != draw && !resize(read)) return 0;
    return (int)cmd(GLC_MAKE_CURRENT, 1, 3, c ? c->host : 0, draw ? draw->host : 0, read ? read->host : 0, 0);
}
GL EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext x) {
    (void)d;
    if (thr.ctx == x && thr.draw == draw && thr.read == read) { if (thr.ring) cmd(GLC_FLUSH, 0, 0, 0, 0, 0, 0); return fine(); }
    if (!x && !thr.ctx) return fine();
    if (!make_current(x, draw, read)) return fail(draw ? EGL_BAD_SURFACE : EGL_BAD_CONTEXT);
    thr.ctx = x; thr.draw = draw; thr.read = read;
    return fine();
}
GL EGLContext eglGetCurrentContext(void) { return thr.ctx; }
GL EGLSurface eglGetCurrentSurface(EGLint which) { return which == EGL_READ ? thr.read : thr.draw; }
GL EGLDisplay eglGetCurrentDisplay(void) { return thr.ctx ? DISPLAY : NULL; }
GL EGLBoolean eglReleaseThread(void) { return eglMakeCurrent(DISPLAY, NULL, NULL, NULL); }
GL EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface x) {
    (void)d;
    Surface *s = x;
    if (!s) return fail(EGL_BAD_SURFACE);
    if (thr.draw == s || thr.read == s) { // the context stays current without it
        cmd(GLC_MAKE_CURRENT, 1, 3, thr.ctx ? thr.ctx->host : 0, 0, 0, 0);
        thr.draw = thr.read = NULL;
    }
    cmd(GLC_DESTROY_SURFACE, 1, 1, s->host, 0, 0, 0);
    if (s->win) ANativeWindow_release(s->win);
    free(s);
    return fine();
}
GL EGLBoolean eglQuerySurface(EGLDisplay d, EGLSurface x, EGLint name, EGLint *v) {
    (void)d;
    Surface *s = x;
    if (!s) return fail(EGL_BAD_SURFACE);
    switch (name) {
    case EGL_WIDTH: *v = s->sized || !s->win ? s->width : ANativeWindow_getWidth(s->win); return fine();
    case EGL_HEIGHT: *v = s->sized || !s->win ? s->height : ANativeWindow_getHeight(s->win); return fine();
    case EGL_CONFIG_ID: *v = s->config + 1; return fine();
    case EGL_SWAP_BEHAVIOR: *v = EGL_BUFFER_DESTROYED; return fine();
    case EGL_RENDER_BUFFER: *v = EGL_BACK_BUFFER; return fine();
    case EGL_MULTISAMPLE_RESOLVE: *v = EGL_MULTISAMPLE_RESOLVE_DEFAULT; return fine();
    case EGL_HORIZONTAL_RESOLUTION: case EGL_VERTICAL_RESOLUTION: case EGL_PIXEL_ASPECT_RATIO: *v = EGL_UNKNOWN; return fine();
    case EGL_LARGEST_PBUFFER: case EGL_MIPMAP_TEXTURE: case EGL_MIPMAP_LEVEL: *v = 0; return fine();
    case EGL_TEXTURE_FORMAT: case EGL_TEXTURE_TARGET: *v = EGL_NO_TEXTURE; return fine();
    case EGL_BUFFER_AGE_EXT:
        *v = s->kept; // the helper draws into one picture and copies it, so this is always the last one
        return fine();
    }
    return fail(EGL_BAD_ATTRIBUTE);
}
GL EGLBoolean eglSurfaceAttrib(EGLDisplay d, EGLSurface s, EGLint name, EGLint v) {
    (void)d; (void)s;
    return name == EGL_SWAP_BEHAVIOR && v != EGL_BUFFER_DESTROYED ? fail(EGL_BAD_MATCH) : fine();
}
GL EGLBoolean eglSwapInterval(EGLDisplay d, EGLint n) {
    (void)d;
    Surface *s = thr.draw;
    if (s && s->win) ANativeWindow_setSwapInterval(s->win, s->interval = n < 0 ? 0 : n > 1 ? 1 : n);
    return fine();
}
GL EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface x) {
    (void)d;
    Surface *s = x;
    if (!s) return fail(EGL_BAD_SURFACE);
    if (!s->win) { cmd(GLC_FLUSH, 1, 0, 0, 0, 0, 0); return fine(); }
    if (thr.ring) publish(thr.ring); // it can draw while we wait for a buffer
    struct ANativeWindowBuffer *b = dequeue(s);
    if (!b) return fail(EGL_BAD_SURFACE);
    if (s->buf_id) cmd(GLC_SWAP, 1, 2, s->host, s->buf_id, 0, 0);
    s->kept = 1;
    s->frame++;
    if (s->time >= 0) { ANativeWindow_setBuffersTimestamp(s->win, s->time); s->time = -1; }
    if (ANativeWindow_queueBuffer(s->win, b, -1)) return fail(EGL_BAD_SURFACE);
    resize(s);
    return fine();
}
GL EGLBoolean eglSwapBuffersWithDamageKHR(EGLDisplay d, EGLSurface s, const EGLint *r, EGLint n) { (void)r; (void)n; return eglSwapBuffers(d, s); }
GL EGLSurface eglCreatePlatformPixmapSurface(EGLDisplay d, EGLConfig c, void *p, const EGLAttrib *a) { (void)d; (void)c; (void)p; (void)a; return null(EGL_BAD_NATIVE_PIXMAP); }
GL EGLBoolean eglCopyBuffers(EGLDisplay d, EGLSurface s, EGLNativePixmapType p) { (void)d; (void)s; (void)p; return fail(EGL_BAD_NATIVE_PIXMAP); }
GL EGLBoolean eglBindTexImage(EGLDisplay d, EGLSurface s, EGLint b) { (void)d; (void)s; (void)b; return fail(EGL_BAD_MATCH); }
GL EGLBoolean eglReleaseTexImage(EGLDisplay d, EGLSurface s, EGLint b) { (void)d; (void)s; (void)b; return fail(EGL_BAD_MATCH); }
GL EGLBoolean eglWaitClient(void) { glFinish(); return fine(); }
GL EGLBoolean eglWaitGL(void) { glFinish(); return fine(); }
GL EGLBoolean eglWaitNative(EGLint e) { (void)e; return fine(); }
GL EGLBoolean eglPresentationTimeANDROID(EGLDisplay d, EGLSurface s, EGLnsecsANDROID t) { (void)d; if (!s) return fail(EGL_BAD_SURFACE); ((Surface *)s)->time = t; return fine(); }

GL EGLImageKHR eglCreateImageKHR(EGLDisplay d, EGLContext c, EGLenum target, EGLClientBuffer b, const EGLint *a) {
    (void)d; (void)c;
    Image i = {0, 0};
    if (target == EGL_NATIVE_BUFFER_ANDROID) {
        if (!b) return null(EGL_BAD_PARAMETER);
        i.id = import(ANativeWindowBuffer_getHardwareBuffer((struct ANativeWindowBuffer *)b));
    } else if (target == EGL_GL_TEXTURE_2D_KHR) {
        int level = 0;
        for (; a && *a != EGL_NONE; a += 2) if (a[0] == EGL_GL_TEXTURE_LEVEL_KHR) level = a[1];
        i.host = cmd(GLC_CREATE_IMAGE, 1, 3, target, (uint64_t)(uintptr_t)b, (uint64_t)level, 0);
    }
    if (!i.id && !i.host) return null(EGL_BAD_PARAMETER);
    Image *out = malloc(sizeof *out);
    *out = i;
    fine();
    return out;
}
GL EGLImage eglCreateImage(EGLDisplay d, EGLContext c, EGLenum target, EGLClientBuffer b, const EGLAttrib *a) {
    EGLint v[] = {EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_NONE};
    for (; a && *a != EGL_NONE; a += 2) if (a[0] == EGL_GL_TEXTURE_LEVEL_KHR) v[1] = (EGLint)a[1];
    return eglCreateImageKHR(d, c, target, b, v);
}
GL EGLBoolean eglDestroyImageKHR(EGLDisplay d, EGLImageKHR x) {
    (void)d;
    Image *i = x;
    if (!i) return fail(EGL_BAD_PARAMETER);
    if (i->id) cmd(GLC_RELEASE, 0, 1, i->id, 0, 0, 0); else cmd(GLC_DESTROY_IMAGE, 0, 1, i->host, 0, 0, 0);
    free(i);
    return fine();
}
GL EGLBoolean eglDestroyImage(EGLDisplay d, EGLImage x) { return eglDestroyImageKHR(d, x); }
GL void glEGLImageTargetTexture2DOES(GLenum target, GLeglImageOES x) { Image *i = x; if (i) cmd(GLC_IMAGE_TARGET, 0, 4, target, i->id, i->host, 0); }
GL void glEGLImageTargetRenderbufferStorageOES(GLenum target, GLeglImageOES x) { Image *i = x; if (i) cmd(GLC_IMAGE_TARGET, 0, 4, target, i->id, i->host, 1); }

GL EGLSyncKHR eglCreateSyncKHR(EGLDisplay d, EGLenum type, const EGLint *a) {
    (void)d;
    if (type != EGL_SYNC_FENCE_KHR && type != EGL_SYNC_NATIVE_FENCE_ANDROID) return null(EGL_BAD_ATTRIBUTE);
    int fd = -1;
    for (; a && *a != EGL_NONE; a += 2) if (a[0] == EGL_SYNC_NATIVE_FENCE_FD_ANDROID) fd = a[1];
    if (fd >= 0) wait_fd(fd); else cmd(GLC_FLUSH, 1, 0, 0, 0, 0, 0);
    Sync *s = malloc(sizeof *s);
    s->type = (int)type;
    fine();
    return s;
}
GL EGLSync eglCreateSync(EGLDisplay d, EGLenum type, const EGLAttrib *a) {
    EGLint v[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, -1, EGL_NONE};
    for (; a && *a != EGL_NONE; a += 2) if (a[0] == EGL_SYNC_NATIVE_FENCE_FD_ANDROID) v[1] = (EGLint)a[1];
    return eglCreateSyncKHR(d, type, v);
}
GL EGLBoolean eglDestroySyncKHR(EGLDisplay d, EGLSyncKHR s) { (void)d; free(s); return fine(); }
GL EGLBoolean eglDestroySync(EGLDisplay d, EGLSync s) { (void)d; free(s); return fine(); }
GL EGLint eglClientWaitSyncKHR(EGLDisplay d, EGLSyncKHR s, EGLint flags, EGLTimeKHR t) { (void)d; (void)s; (void)flags; (void)t; fine(); return EGL_CONDITION_SATISFIED_KHR; }
GL EGLint eglClientWaitSync(EGLDisplay d, EGLSync s, EGLint flags, EGLTime t) { (void)d; (void)s; (void)flags; (void)t; fine(); return EGL_CONDITION_SATISFIED; }
GL EGLint eglWaitSyncKHR(EGLDisplay d, EGLSyncKHR s, EGLint flags) { (void)d; (void)s; (void)flags; return (EGLint)fine(); }
GL EGLBoolean eglWaitSync(EGLDisplay d, EGLSync s, EGLint flags) { (void)d; (void)s; (void)flags; return fine(); }
GL EGLBoolean eglGetSyncAttribKHR(EGLDisplay d, EGLSyncKHR s, EGLint name, EGLint *v) {
    (void)d;
    switch (name) {
    case EGL_SYNC_TYPE_KHR: *v = ((Sync *)s)->type; return fine();
    case EGL_SYNC_STATUS_KHR: *v = EGL_SIGNALED_KHR; return fine();
    case EGL_SYNC_CONDITION_KHR: *v = EGL_SYNC_PRIOR_COMMANDS_COMPLETE_KHR; return fine();
    }
    return fail(EGL_BAD_ATTRIBUTE);
}
GL EGLBoolean eglGetSyncAttrib(EGLDisplay d, EGLSync s, EGLint name, EGLAttrib *v) { EGLint x = 0; EGLBoolean ok = eglGetSyncAttribKHR(d, s, name, &x); if (ok) *v = x; return ok; }
GL EGLint eglDupNativeFenceFDANDROID(EGLDisplay d, EGLSyncKHR s) { (void)d; (void)s; fine(); return (EGLint)syscall(0x774A); }

typedef void (*Proc)(void);
GL Proc eglGetProcAddress(const char *name) {
#define E(f) {#f, (void *)f}
    static const struct { const char *name; void *f; } more[] = {
        E(glEGLImageTargetTexture2DOES), E(glEGLImageTargetRenderbufferStorageOES), E(glInsertEventMarkerEXT), E(glPushGroupMarkerEXT), E(glPopGroupMarkerEXT),
        E(eglGetError), E(eglGetDisplay), E(eglGetPlatformDisplay), E(eglInitialize), E(eglTerminate), E(eglQueryString), E(eglGetConfigAttrib), E(eglGetConfigs), E(eglChooseConfig),
        E(eglBindAPI), E(eglQueryAPI), E(eglCreateContext), E(eglDestroyContext), E(eglQueryContext), E(eglCreateWindowSurface), E(eglCreatePlatformWindowSurface), E(eglCreatePlatformPixmapSurface), E(eglCreatePbufferSurface),
        E(eglCreatePixmapSurface), E(eglMakeCurrent), E(eglGetCurrentContext), E(eglGetCurrentSurface), E(eglGetCurrentDisplay), E(eglReleaseThread), E(eglDestroySurface), E(eglQuerySurface),
        E(eglSurfaceAttrib), E(eglSwapInterval), E(eglSwapBuffers), E(eglSwapBuffersWithDamageKHR), E(eglCopyBuffers), E(eglBindTexImage), E(eglReleaseTexImage), E(eglWaitClient), E(eglWaitGL),
        E(eglWaitNative), E(eglPresentationTimeANDROID), E(eglCreateImageKHR), E(eglCreateImage), E(eglDestroyImageKHR), E(eglDestroyImage), E(eglCreateSyncKHR), E(eglCreateSync),
        E(eglDestroySyncKHR), E(eglDestroySync), E(eglClientWaitSyncKHR), E(eglClientWaitSync), E(eglWaitSyncKHR), E(eglWaitSync), E(eglGetSyncAttribKHR), E(eglGetSyncAttrib), E(eglDupNativeFenceFDANDROID),
        // Extensions that became part of version 3 under the same name.
        {"glBindVertexArrayOES", (void *)glBindVertexArray}, {"glDeleteVertexArraysOES", (void *)glDeleteVertexArrays}, {"glGenVertexArraysOES", (void *)glGenVertexArrays},
        {"glIsVertexArrayOES", (void *)glIsVertexArray}, {"glGetProgramBinaryOES", (void *)glGetProgramBinary}, {"glProgramBinaryOES", (void *)glProgramBinary},
        {"glTexStorage2DEXT", (void *)glTexStorage2D}, {"glTexStorage3DEXT", (void *)glTexStorage3D}, {"glMapBufferRangeEXT", (void *)glMapBufferRange},
        {"glFlushMappedBufferRangeEXT", (void *)glFlushMappedBufferRange}, {"glUnmapBufferOES", (void *)glUnmapBuffer},
    };
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) if (!strcmp(name, more[i].name)) return (Proc)more[i].f;
    for (size_t i = 0; i < sizeof gl_functions / sizeof *gl_functions; i++) if (!strcmp(name, gl_functions[i].name)) return (Proc)gl_functions[i].f;
    return NULL;
}
