// libwkgfx.so: graphics buffers for Android programs running on wkernel.
//
// Loaded into every Android process with LD_PRELOAD (run-apk.ps1). Two jobs:
//
// 1. gralloc. There is no allocator / mapper HAL, so this library replaces libui's
//    GraphicBufferAllocator and GraphicBufferMapper (exported C++ methods that libui and the
//    other system libraries call through the PLT, so a preloaded definition wins). A buffer
//    is a memfd; its native_handle carries the fd plus a description, so it survives binder
//    and fork like a real one. Hardware bitmaps, AImageReader, BufferQueue, AHardwareBuffer
//    all allocate through here.
//
// 2. EGL for windows that are not the screen. wkernel's EGL driver renders every window
//    surface to the screen. Here each other window (an AImageReader for
//    Bitmap.createBitmap(Picture), a TextureView's SurfaceTexture, ...) gets an offscreen
//    pbuffer instead; eglSwapBuffers reads the pixels back into a buffer dequeued from that
//    window and queues it. EGL_NATIVE_BUFFER_ANDROID images are made from a texture holding
//    the buffer's pixels; one EGLImage per buffer is kept, so a hardware bitmap uploaded on
//    HWUI's uploader thread (its own context) is the same storage the render thread draws.
//
// WkHost names the screen window by putting its android::Surface* (hex) in WKGFX_PRESENT.
// Built with the NDK by tools/build-wkgfx.ps1. Needs only libc and libdl: EGL and GL are
// found with dlsym when first used.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))

static void logf_(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    (void)!write(2, buf, n);
}
#define LOG(...) logf_("[wkgfx] " __VA_ARGS__)

// ---------------------------------------------------------------------------------------
// Android structures (stable ABI, from system/window.h and cutils/native_handle.h)

typedef struct native_handle {
    int version; // sizeof(native_handle_t)
    int numFds;
    int numInts;
    int data[];
} native_handle_t;

typedef struct android_native_base_t {
    int magic;
    int version;
    void *reserved[4];
    void (*incRef)(struct android_native_base_t *base);
    void (*decRef)(struct android_native_base_t *base);
} android_native_base_t;

typedef struct ANativeWindowBuffer {
    android_native_base_t common;
    int width;
    int height;
    int stride;
    int format;
    int usage_deprecated;
    uintptr_t layerCount;
    void *reserved[1];
    const native_handle_t *handle;
    uint64_t usage;
    void *reserved_proc[7];
} ANativeWindowBuffer;

typedef struct ANativeWindow {
    android_native_base_t common;
    const uint32_t flags;
    const int minSwapInterval;
    const int maxSwapInterval;
    const float xdpi;
    const float ydpi;
    intptr_t oem[4];
    int (*setSwapInterval)(struct ANativeWindow *, int);
    void *dequeueBuffer_DEPRECATED;
    void *lockBuffer_DEPRECATED;
    void *queueBuffer_DEPRECATED;
    int (*query)(const struct ANativeWindow *, int what, int *value);
    int (*perform)(struct ANativeWindow *, int operation, ...);
    void *cancelBuffer_DEPRECATED;
    int (*dequeueBuffer)(struct ANativeWindow *, ANativeWindowBuffer **, int *fenceFd);
    int (*queueBuffer)(struct ANativeWindow *, ANativeWindowBuffer *, int fenceFd);
    int (*cancelBuffer)(struct ANativeWindow *, ANativeWindowBuffer *, int fenceFd);
} ANativeWindow;

#define MAKE_MAGIC(a, b, c, d) (((unsigned)(a) << 24) | ((unsigned)(b) << 16) | ((unsigned)(c) << 8) | (unsigned)(d))
#define WINDOW_MAGIC MAKE_MAGIC('_', 'w', 'n', 'd')

enum {
    NATIVE_WINDOW_DEFAULT_WIDTH = 6,
    NATIVE_WINDOW_DEFAULT_HEIGHT = 7,
};
enum {
    NATIVE_WINDOW_SET_USAGE = 0,
    NATIVE_WINDOW_SET_BUFFERS_FORMAT = 9,
    NATIVE_WINDOW_API_CONNECT = 13,
    NATIVE_WINDOW_API_DISCONNECT = 14,
};
#define NATIVE_WINDOW_API_EGL 1

typedef struct Rect {
    int32_t left, top, right, bottom;
} Rect;

typedef struct android_ycbcr {
    void *y, *cb, *cr;
    size_t ystride, cstride, chroma_step;
    uint32_t reserved[8];
} android_ycbcr;

// HAL pixel formats
enum {
    FMT_RGBA_8888 = 1,
    FMT_RGBX_8888 = 2,
    FMT_RGB_888 = 3,
    FMT_RGB_565 = 4,
    FMT_BGRA_8888 = 5,
    FMT_YCBCR_422_SP = 0x10,
    FMT_YCRCB_420_SP = 0x11, // NV21
    FMT_YCBCR_422_I = 0x14,
    FMT_RGBA_FP16 = 0x16,
    FMT_RAW16 = 0x20,
    FMT_BLOB = 0x21,
    FMT_YCBCR_420_888 = 0x23,
    FMT_RGBA_1010102 = 0x2B,
    FMT_Y8 = 0x20203859,
    FMT_Y16 = 0x20363159,
    FMT_YV12 = 0x32315659,
};

#define USAGE_SW_WRITE_MASK 0xF0ull

// ---------------------------------------------------------------------------------------
// Buffers

#define WK_MAGIC 0x424b4757 // "WGKB"
enum { I_MAGIC, I_W, I_H, I_STRIDE, I_FORMAT, I_LAYERS, I_USAGE_LO, I_USAGE_HI, I_SIZE, I_ID_LO, I_ID_HI, NINTS };

static int hi(const native_handle_t *h, int i) { return h->data[h->numFds + i]; }
static int is_wk(const native_handle_t *h) {
    return h && h->numFds == 1 && h->numInts >= NINTS && hi(h, I_MAGIC) == WK_MAGIC;
}
static uint64_t buf_id(const native_handle_t *h) {
    return ((uint64_t)(uint32_t)hi(h, I_ID_HI) << 32) | (uint32_t)hi(h, I_ID_LO);
}

static int is_yuv420(int f) { return f == FMT_YV12 || f == FMT_YCRCB_420_SP || f == FMT_YCBCR_420_888; }

static int bytes_per_pixel(int f) {
    switch (f) {
    case FMT_RGB_888: return 3;
    case FMT_RGB_565: case FMT_RAW16: case FMT_Y16: case FMT_YCBCR_422_SP: case FMT_YCBCR_422_I: return 2;
    case FMT_RGBA_FP16: return 8;
    case FMT_BLOB: case FMT_Y8: return 1;
    default: return is_yuv420(f) ? 1 : 4;
    }
}

static uint32_t stride_for(int f, uint32_t w) {
    if (is_yuv420(f) || f == FMT_Y8 || f == FMT_Y16) return (w + 15) & ~15u;
    return w;
}

static size_t size_for(int f, uint32_t w, uint32_t h, uint32_t stride, uint32_t layers) {
    size_t s;
    if (f == FMT_BLOB) {
        s = (size_t)w * h;
    } else if (f == FMT_YV12) {
        size_t cstride = ((stride / 2) + 15) & ~(size_t)15;
        s = (size_t)stride * h + cstride * ((h + 1) / 2) * 2;
    } else if (is_yuv420(f)) {
        s = (size_t)stride * h + (size_t)stride * ((h + 1) / 2);
    } else {
        s = (size_t)stride * h * bytes_per_pixel(f);
    }
    s *= layers ? layers : 1;
    return (s + 4095) & ~(size_t)4095;
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

// Per handle (this process): where the buffer is mapped.
struct mapping {
    const native_handle_t *h;
    void *addr;
    size_t size;
    struct mapping *next;
};
static struct mapping *g_maps;

// Per buffer (this process): live handles, and the EGLImage made for it.
struct bufinfo {
    uint64_t id;
    int handles;
    void *dpy; // EGLDisplay of the image
    void *image; // EGLImageKHR, kept until the last handle goes away
    int image_refs; // eglCreateImageKHR results not yet destroyed by the program
    int dirty; // the CPU wrote the pixels after the image was made
    struct bufinfo *next;
};
static struct bufinfo *g_bufs;

static struct bufinfo *buf_find(uint64_t id, int create) {
    for (struct bufinfo *b = g_bufs; b; b = b->next)
        if (b->id == id) return b;
    if (!create) return NULL;
    struct bufinfo *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->id = id;
    b->next = g_bufs;
    g_bufs = b;
    return b;
}

static void destroy_image(void *dpy, void *image);

static void buf_handle_added(uint64_t id) {
    pthread_mutex_lock(&g_lock);
    struct bufinfo *b = buf_find(id, 1);
    if (b) b->handles++;
    pthread_mutex_unlock(&g_lock);
}

static void buf_handle_removed(uint64_t id) {
    void *dpy = NULL, *image = NULL;
    pthread_mutex_lock(&g_lock);
    for (struct bufinfo **pp = &g_bufs; *pp; pp = &(*pp)->next) {
        struct bufinfo *b = *pp;
        if (b->id != id) continue;
        if (--b->handles <= 0) {
            dpy = b->dpy;
            image = b->image;
            *pp = b->next;
            free(b);
        }
        break;
    }
    pthread_mutex_unlock(&g_lock);
    if (image) destroy_image(dpy, image);
}

static void *map_handle(const native_handle_t *h, size_t *out_size) {
    void *addr = NULL;
    size_t size = (size_t)(uint32_t)hi(h, I_SIZE);
    pthread_mutex_lock(&g_lock);
    for (struct mapping *m = g_maps; m; m = m->next) {
        if (m->h == h) {
            addr = m->addr;
            break;
        }
    }
    if (!addr) {
        void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, h->data[0], 0);
        if (p != MAP_FAILED) {
            struct mapping *m = calloc(1, sizeof *m);
            if (m) {
                m->h = h;
                m->addr = p;
                m->size = size;
                m->next = g_maps;
                g_maps = m;
                addr = p;
            } else {
                munmap(p, size);
            }
        } else {
            LOG("mmap of buffer fd %d (%zu bytes) failed: %d", h->data[0], size, errno);
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (out_size) *out_size = size;
    return addr;
}

static void unmap_handle(const native_handle_t *h) {
    pthread_mutex_lock(&g_lock);
    for (struct mapping **pp = &g_maps; *pp; pp = &(*pp)->next) {
        struct mapping *m = *pp;
        if (m->h == h) {
            *pp = m->next;
            munmap(m->addr, m->size);
            free(m);
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static native_handle_t *new_handle(int nints) {
    native_handle_t *h = calloc(1, sizeof(native_handle_t) + sizeof(int) * (1 + nints));
    if (!h) return NULL;
    h->version = sizeof(native_handle_t);
    h->numFds = 1;
    h->numInts = nints;
    return h;
}

static void delete_handle(const native_handle_t *h) {
    if (!is_wk(h)) return;
    uint64_t id = buf_id(h);
    unmap_handle(h);
    close(h->data[0]);
    free((void *)h);
    buf_handle_removed(id);
}

static int wk_allocate(uint32_t w, uint32_t h, int format, uint32_t layers, uint64_t usage,
                       const native_handle_t **out, uint32_t *out_stride) {
    static uint32_t counter;
    if (!out || w == 0 || h == 0) return -EINVAL;
    if (layers == 0) layers = 1;
    uint32_t stride = stride_for(format, w);
    size_t size = size_for(format, w, h, stride, layers);
    int fd = (int)syscall(__NR_memfd_create, "wkgfx-buffer", 1 /* MFD_CLOEXEC */);
    if (fd < 0) {
        LOG("memfd_create failed: %d", errno);
        return -ENOMEM;
    }
    if (ftruncate(fd, (off_t)size) != 0) {
        LOG("ftruncate %zu failed: %d", size, errno);
        close(fd);
        return -ENOMEM;
    }
    native_handle_t *nh = new_handle(NINTS);
    if (!nh) {
        close(fd);
        return -ENOMEM;
    }
    uint64_t id = ((uint64_t)getpid() << 32) | __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED);
    int *v = nh->data + 1;
    nh->data[0] = fd;
    v[I_MAGIC] = WK_MAGIC;
    v[I_W] = (int)w;
    v[I_H] = (int)h;
    v[I_STRIDE] = (int)stride;
    v[I_FORMAT] = format;
    v[I_LAYERS] = (int)layers;
    v[I_USAGE_LO] = (int)(uint32_t)usage;
    v[I_USAGE_HI] = (int)(uint32_t)(usage >> 32);
    v[I_SIZE] = (int)size;
    v[I_ID_LO] = (int)(uint32_t)id;
    v[I_ID_HI] = (int)(uint32_t)(id >> 32);
    buf_handle_added(id);
    *out = nh;
    if (out_stride) *out_stride = stride;
    return 0;
}

// --- android::GraphicBufferAllocator ---------------------------------------------------

EXPORT void ga_ctor(void *self) __asm__("_ZN7android22GraphicBufferAllocatorC1Ev");
EXPORT void ga_ctor(void *self) { memset(self, 0, 16); }
EXPORT void ga_ctor2(void *self) __asm__("_ZN7android22GraphicBufferAllocatorC2Ev");
EXPORT void ga_ctor2(void *self) { memset(self, 0, 16); }

EXPORT int ga_allocate(void *self, uint32_t w, uint32_t h, int format, uint32_t layers, uint64_t usage,
                       const native_handle_t **handle, uint32_t *stride, uint64_t graphicBufferId,
                       void *requestorName)
    __asm__("_ZN7android22GraphicBufferAllocator8allocateEjjijmPPK13native_handlePjmNSt3__112basic_"
            "stringIcNS6_11char_traitsIcEENS6_9allocatorIcEEEE");
EXPORT int ga_allocate(void *self, uint32_t w, uint32_t h, int format, uint32_t layers, uint64_t usage,
                       const native_handle_t **handle, uint32_t *stride, uint64_t graphicBufferId,
                       void *requestorName) {
    (void)self, (void)graphicBufferId, (void)requestorName;
    return wk_allocate(w, h, format, layers, usage, handle, stride);
}

EXPORT int ga_allocate_helper(void *self, uint32_t w, uint32_t h, int format, uint32_t layers, uint64_t usage,
                              const native_handle_t **handle, uint32_t *stride, void *requestorName,
                              _Bool importBuffer)
    __asm__("_ZN7android22GraphicBufferAllocator14allocateHelperEjjijmPPK13native_handlePjNSt3__112basic_"
            "stringIcNS6_11char_traitsIcEENS6_9allocatorIcEEEEb");
EXPORT int ga_allocate_helper(void *self, uint32_t w, uint32_t h, int format, uint32_t layers, uint64_t usage,
                              const native_handle_t **handle, uint32_t *stride, void *requestorName,
                              _Bool importBuffer) {
    (void)self, (void)requestorName, (void)importBuffer;
    return wk_allocate(w, h, format, layers, usage, handle, stride);
}

EXPORT int ga_free(void *self, const native_handle_t *h) __asm__("_ZN7android22GraphicBufferAllocator4freeEPK13native_handle");
EXPORT int ga_free(void *self, const native_handle_t *h) {
    (void)self;
    delete_handle(h);
    return 0;
}

// --- android::GraphicBufferMapper ------------------------------------------------------

EXPORT void gm_ctor(void *self) __asm__("_ZN7android19GraphicBufferMapperC1Ev");
EXPORT void gm_ctor(void *self) {
    memset(self, 0, 16);
    ((int *)self)[2] = 1; // mMapperVersion = GRALLOC_3
}
EXPORT void gm_ctor2(void *self) __asm__("_ZN7android19GraphicBufferMapperC2Ev");
EXPORT void gm_ctor2(void *self) { gm_ctor(self); }

EXPORT void gm_preload(void) __asm__("_ZN7android19GraphicBufferMapper10preloadHalEv");
EXPORT void gm_preload(void) {}

EXPORT int gm_import(void *self, const native_handle_t *raw, uint32_t w, uint32_t h, uint32_t layers, int format,
                     uint64_t usage, uint32_t stride, const native_handle_t **out)
    __asm__("_ZN7android19GraphicBufferMapper12importBufferEPK13native_handlejjjimjPS3_");
EXPORT int gm_import(void *self, const native_handle_t *raw, uint32_t w, uint32_t h, uint32_t layers, int format,
                     uint64_t usage, uint32_t stride, const native_handle_t **out) {
    (void)self, (void)w, (void)h, (void)layers, (void)format, (void)usage, (void)stride;
    if (!out || !is_wk(raw)) {
        LOG("importBuffer: not a wkgfx buffer handle");
        return -EINVAL;
    }
    native_handle_t *nh = new_handle(raw->numInts);
    if (!nh) return -ENOMEM;
    nh->data[0] = fcntl(raw->data[0], 1030 /* F_DUPFD_CLOEXEC */, 0);
    if (nh->data[0] < 0) {
        free(nh);
        return -errno;
    }
    memcpy(nh->data + 1, raw->data + 1, sizeof(int) * raw->numInts);
    buf_handle_added(buf_id(nh));
    *out = nh;
    return 0;
}

EXPORT int gm_free(void *self, const native_handle_t *h) __asm__("_ZN7android19GraphicBufferMapper10freeBufferEPK13native_handle");
EXPORT int gm_free(void *self, const native_handle_t *h) {
    (void)self;
    delete_handle(h);
    return 0;
}

EXPORT int gm_transport_size(void *self, const native_handle_t *h, uint32_t *fds, uint32_t *ints)
    __asm__("_ZN7android19GraphicBufferMapper16getTransportSizeEPK13native_handlePjS4_");
EXPORT int gm_transport_size(void *self, const native_handle_t *h, uint32_t *fds, uint32_t *ints) {
    (void)self;
    if (!h) return -EINVAL;
    if (fds) *fds = (uint32_t)h->numFds;
    if (ints) *ints = (uint32_t)h->numInts;
    return 0;
}

EXPORT int gm_is_supported(void *self, uint32_t w, uint32_t h, int format, uint32_t layers, uint64_t usage, _Bool *out)
    __asm__("_ZN7android19GraphicBufferMapper11isSupportedEjjijmPb");
EXPORT int gm_is_supported(void *self, uint32_t w, uint32_t h, int format, uint32_t layers, uint64_t usage, _Bool *out) {
    (void)self, (void)w, (void)h, (void)format, (void)layers, (void)usage;
    if (out) *out = 1;
    return 0;
}

static int lock_common(const native_handle_t *h, uint64_t usage, void **vaddr, int fence, int32_t *bpp, int32_t *bps) {
    if (fence >= 0) close(fence);
    if (!is_wk(h) || !vaddr) return -EINVAL;
    void *p = map_handle(h, NULL);
    if (!p) return -ENOMEM;
    *vaddr = p;
    int b = bytes_per_pixel(hi(h, I_FORMAT));
    if (bpp) *bpp = b;
    if (bps) *bps = b * hi(h, I_STRIDE);
    if (usage & USAGE_SW_WRITE_MASK) {
        pthread_mutex_lock(&g_lock);
        struct bufinfo *bi = buf_find(buf_id(h), 0);
        if (bi && bi->image) bi->dirty = 1;
        pthread_mutex_unlock(&g_lock);
    }
    return 0;
}

EXPORT int gm_lock(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, void **vaddr, int32_t *bpp, int32_t *bps)
    __asm__("_ZN7android19GraphicBufferMapper4lockEPK13native_handlejRKNS_4RectEPPvPiS9_");
EXPORT int gm_lock(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, void **vaddr, int32_t *bpp, int32_t *bps) {
    (void)self, (void)r;
    return lock_common(h, usage, vaddr, -1, bpp, bps);
}

EXPORT int gm_lock_async(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, void **vaddr, int fence,
                         int32_t *bpp, int32_t *bps)
    __asm__("_ZN7android19GraphicBufferMapper9lockAsyncEPK13native_handlejRKNS_4RectEPPviPiS9_");
EXPORT int gm_lock_async(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, void **vaddr, int fence,
                         int32_t *bpp, int32_t *bps) {
    (void)self, (void)r;
    return lock_common(h, usage, vaddr, fence, bpp, bps);
}

EXPORT int gm_lock_async64(void *self, const native_handle_t *h, uint64_t prod, uint64_t cons, const Rect *r, void **vaddr,
                           int fence, int32_t *bpp, int32_t *bps)
    __asm__("_ZN7android19GraphicBufferMapper9lockAsyncEPK13native_handlemmRKNS_4RectEPPviPiS9_");
EXPORT int gm_lock_async64(void *self, const native_handle_t *h, uint64_t prod, uint64_t cons, const Rect *r, void **vaddr,
                           int fence, int32_t *bpp, int32_t *bps) {
    (void)self, (void)r;
    return lock_common(h, prod | cons, vaddr, fence, bpp, bps);
}

static int lock_ycbcr(const native_handle_t *h, android_ycbcr *out, int fence) {
    if (fence >= 0) close(fence);
    if (!is_wk(h) || !out) return -EINVAL;
    int f = hi(h, I_FORMAT);
    if (!is_yuv420(f)) return -EINVAL;
    uint8_t *base = map_handle(h, NULL);
    if (!base) return -ENOMEM;
    size_t stride = (size_t)hi(h, I_STRIDE), height = (size_t)hi(h, I_H);
    size_t ysize = stride * height;
    memset(out, 0, sizeof *out);
    out->y = base;
    out->ystride = stride;
    if (f == FMT_YV12) {
        size_t cstride = ((stride / 2) + 15) & ~(size_t)15;
        out->cstride = cstride;
        out->cr = base + ysize;
        out->cb = base + ysize + cstride * ((height + 1) / 2);
        out->chroma_step = 1;
    } else if (f == FMT_YCRCB_420_SP) {
        out->cstride = stride;
        out->cr = base + ysize;
        out->cb = base + ysize + 1;
        out->chroma_step = 2;
    } else { // YCbCr_420_888: NV12-style
        out->cstride = stride;
        out->cb = base + ysize;
        out->cr = base + ysize + 1;
        out->chroma_step = 2;
    }
    return 0;
}

EXPORT int gm_lock_ycbcr(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, android_ycbcr *out)
    __asm__("_ZN7android19GraphicBufferMapper9lockYCbCrEPK13native_handlejRKNS_4RectEP13android_ycbcr");
EXPORT int gm_lock_ycbcr(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, android_ycbcr *out) {
    (void)self, (void)usage, (void)r;
    return lock_ycbcr(h, out, -1);
}

EXPORT int gm_lock_async_ycbcr(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, android_ycbcr *out, int fence)
    __asm__("_ZN7android19GraphicBufferMapper14lockAsyncYCbCrEPK13native_handlejRKNS_4RectEP13android_ycbcri");
EXPORT int gm_lock_async_ycbcr(void *self, const native_handle_t *h, uint32_t usage, const Rect *r, android_ycbcr *out, int fence) {
    (void)self, (void)usage, (void)r;
    return lock_ycbcr(h, out, fence);
}

EXPORT int gm_unlock(void *self, const native_handle_t *h) __asm__("_ZN7android19GraphicBufferMapper6unlockEPK13native_handle");
EXPORT int gm_unlock(void *self, const native_handle_t *h) {
    (void)self, (void)h;
    return 0;
}

EXPORT int gm_unlock_async(void *self, const native_handle_t *h, int *fence)
    __asm__("_ZN7android19GraphicBufferMapper11unlockAsyncEPK13native_handlePi");
EXPORT int gm_unlock_async(void *self, const native_handle_t *h, int *fence) {
    (void)self, (void)h;
    if (fence) *fence = -1;
    return 0;
}

// ---------------------------------------------------------------------------------------
// EGL / GL

typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext, *EGLImageKHR, *EGLClientBuffer;
typedef int32_t EGLint;
typedef unsigned EGLBoolean, EGLenum;
typedef unsigned GLenum, GLuint;
typedef int GLint, GLsizei;

#define EGL_TRUE 1
#define EGL_NONE 0x3038
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_GL_TEXTURE_2D_KHR 0x30B1
#define EGL_IMAGE_PRESERVED_KHR 0x30D2
#define EGL_NATIVE_BUFFER_ANDROID 0x3140
// wkernel: this pbuffer is an offscreen target (never the screen window).
#define WK_EGL_OFFSCREEN 0x7747

#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_UNSIGNED_BYTE 0x1401
#define GL_RGBA 0x1908
#define GL_RGB 0x1907
#define GL_VERSION 0x1F02
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_PACK_ROW_LENGTH 0x0D02
#define GL_PACK_SKIP_ROWS 0x0D03
#define GL_PACK_SKIP_PIXELS 0x0D04
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#define GL_UNPACK_SKIP_ROWS 0x0CF3
#define GL_UNPACK_SKIP_PIXELS 0x0CF4
#define GL_PIXEL_PACK_BUFFER 0x88EB
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#define GL_PIXEL_PACK_BUFFER_BINDING 0x88ED
#define GL_PIXEL_UNPACK_BUFFER_BINDING 0x88EF
#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#define GL_HALF_FLOAT 0x140B
#define GL_RGBA16F 0x881A
#define GL_UNSIGNED_SHORT_5_6_5 0x8363
#define GL_RGB10_A2 0x8059
#define GL_UNSIGNED_INT_2_10_10_10_REV 0x8368
#define GL_BGRA_EXT 0x80E1

static void *egl_sym(const char *name) {
    static void *libegl;
    void *p = dlsym(RTLD_NEXT, name);
    if (p) return p;
    if (!libegl) libegl = dlopen("libEGL.so", RTLD_NOW);
    return libegl ? dlsym(libegl, name) : NULL;
}

#define REAL(name, ret, ...)                                   \
    static ret (*real_##name)(__VA_ARGS__);                     \
    if (!real_##name) real_##name = (ret(*)(__VA_ARGS__))egl_sym(#name)

static struct {
    void (*GetIntegerv)(GLenum, GLint *);
    const unsigned char *(*GetString)(GLenum);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*BindBuffer)(GLenum, GLuint);
    void (*PixelStorei)(GLenum, GLint);
    void (*ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
    void (*GenTextures)(GLsizei, GLuint *);
    void (*DeleteTextures)(GLsizei, const GLuint *);
    void (*BindTexture)(GLenum, GLuint);
    void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    void (*EGLImageTargetTexture2DOES)(GLenum, void *);
    void (*Finish)(void);
} gl;

static int gl_load(void) {
    if (gl.EGLImageTargetTexture2DOES) return 1;
#define L(f) gl.f = dlsym(RTLD_DEFAULT, "gl" #f)
    L(GetIntegerv); L(GetString); L(BindFramebuffer); L(BindBuffer); L(PixelStorei); L(ReadPixels);
    L(GenTextures); L(DeleteTextures); L(BindTexture); L(TexImage2D); L(TexSubImage2D); L(Finish);
    L(EGLImageTargetTexture2DOES);
#undef L
    return gl.GetIntegerv && gl.GetString && gl.BindFramebuffer && gl.BindBuffer && gl.PixelStorei &&
           gl.ReadPixels && gl.GenTextures && gl.DeleteTextures && gl.BindTexture && gl.TexImage2D &&
           gl.TexSubImage2D && gl.EGLImageTargetTexture2DOES;
}

static int gl_es3(void) {
    const unsigned char *v = gl.GetString(GL_VERSION); // "OpenGL ES 3.0 ..."
    return v && strlen((const char *)v) > 10 && v[10] >= '3';
}

static void destroy_image(void *dpy, void *image) {
    REAL(eglDestroyImageKHR, EGLBoolean, EGLDisplay, EGLImageKHR);
    if (real_eglDestroyImageKHR && image) real_eglDestroyImageKHR(dpy, image);
}

// Upload format for a buffer's pixels: internal format, format, type.
static int gl_format(int f, int es3, GLint *ifmt, GLenum *fmt, GLenum *type) {
    *type = GL_UNSIGNED_BYTE;
    switch (f) {
    case FMT_RGBA_8888: case FMT_RGBX_8888: *ifmt = GL_RGBA; *fmt = GL_RGBA; return 1;
    case FMT_BGRA_8888: *ifmt = GL_BGRA_EXT; *fmt = GL_BGRA_EXT; return 1;
    case FMT_RGB_888: *ifmt = GL_RGB; *fmt = GL_RGB; return 1;
    case FMT_RGB_565: *ifmt = GL_RGB; *fmt = GL_RGB; *type = GL_UNSIGNED_SHORT_5_6_5; return 1;
    case FMT_RGBA_FP16: if (!es3) return 0; *ifmt = GL_RGBA16F; *fmt = GL_RGBA; *type = GL_HALF_FLOAT; return 1;
    case FMT_RGBA_1010102: if (!es3) return 0; *ifmt = GL_RGB10_A2; *fmt = GL_RGBA; *type = GL_UNSIGNED_INT_2_10_10_10_REV; return 1;
    default: return 0;
    }
}

// Upload the buffer's pixels into texture `tex` (bound to GL_TEXTURE_2D here). With
// `image` set, the texture is made a sibling of that EGLImage and the pixels go there.
static int upload_pixels(const native_handle_t *h, GLuint tex, void *image) {
    int es3 = gl_es3();
    GLint ifmt;
    GLenum fmt, type;
    if (!gl_format(hi(h, I_FORMAT), es3, &ifmt, &fmt, &type)) {
        LOG("no GL upload for buffer format %#x", hi(h, I_FORMAT));
        return 0;
    }
    int w = hi(h, I_W), ht = hi(h, I_H), stride = hi(h, I_STRIDE);
    if (!es3 && stride != w) return 0;
    const void *pixels = map_handle(h, NULL);
    if (!pixels) return 0;
    GLint prev_tex = 0, align = 4, rowlen = 0, skiprows = 0, skippix = 0, unpack_buf = 0;
    gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    gl.GetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    if (es3) {
        gl.GetIntegerv(GL_UNPACK_ROW_LENGTH, &rowlen);
        gl.GetIntegerv(GL_UNPACK_SKIP_ROWS, &skiprows);
        gl.GetIntegerv(GL_UNPACK_SKIP_PIXELS, &skippix);
        gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buf);
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, stride);
        gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    }
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    if (image) {
        gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, image);
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, ht, fmt, type, pixels);
    } else {
        gl.TexImage2D(GL_TEXTURE_2D, 0, ifmt, w, ht, 0, fmt, type, pixels);
    }
    gl.BindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, align);
    if (es3) {
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, rowlen);
        gl.PixelStorei(GL_UNPACK_SKIP_ROWS, skiprows);
        gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, skippix);
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)unpack_buf);
    }
    return 1;
}

// A context of our own for threads that have none, used under g_ctx_lock.
static pthread_mutex_t g_ctx_lock = PTHREAD_MUTEX_INITIALIZER;
static EGLContext g_ctx;
static EGLSurface g_ctx_surface;

#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_SURFACE_TYPE 0x3033
#define EGL_PBUFFER_BIT 0x0001
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_CONTEXT_CLIENT_VERSION 0x3098

static EGLContext private_context_begin(EGLDisplay dpy) {
    REAL(eglChooseConfig, EGLBoolean, EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    REAL(eglCreateContext, EGLContext, EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    REAL(eglCreatePbufferSurface, EGLSurface, EGLDisplay, EGLConfig, const EGLint *);
    REAL(eglMakeCurrent, EGLBoolean, EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    pthread_mutex_lock(&g_ctx_lock);
    if (!g_ctx) {
        EGLint ca[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                       EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
        EGLConfig cfg = NULL;
        EGLint n = 0;
        if (real_eglChooseConfig(dpy, ca, &cfg, 1, &n) && n > 0) {
            EGLint v3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
            EGLint v2[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
            g_ctx = real_eglCreateContext(dpy, cfg, NULL, v3);
            if (!g_ctx) g_ctx = real_eglCreateContext(dpy, cfg, NULL, v2);
            EGLint pa[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, WK_EGL_OFFSCREEN, 1, EGL_NONE};
            g_ctx_surface = g_ctx ? real_eglCreatePbufferSurface(dpy, cfg, pa) : NULL;
        }
    }
    if (!g_ctx || !g_ctx_surface || !real_eglMakeCurrent(dpy, g_ctx_surface, g_ctx_surface, g_ctx)) {
        pthread_mutex_unlock(&g_ctx_lock);
        return NULL;
    }
    return g_ctx;
}

static void private_context_end(EGLDisplay dpy) {
    REAL(eglMakeCurrent, EGLBoolean, EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    real_eglMakeCurrent(dpy, NULL, NULL, NULL);
    pthread_mutex_unlock(&g_ctx_lock);
}

// Copy a buffer's pixels (now in memory) into its EGLImage, if it has one.
static void refresh_image(const native_handle_t *h, void *image) {
    GLuint tex = 0;
    gl.GenTextures(1, &tex);
    upload_pixels(h, tex, image);
    gl.DeleteTextures(1, &tex);
}

EXPORT EGLImageKHR eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target, EGLClientBuffer buffer,
                                     const EGLint *attribs) {
    REAL(eglCreateImageKHR, EGLImageKHR, EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
    REAL(eglGetCurrentContext, EGLContext, void);
    if (target != EGL_NATIVE_BUFFER_ANDROID || !buffer)
        return real_eglCreateImageKHR(dpy, ctx, target, buffer, attribs);
    const native_handle_t *h = ((ANativeWindowBuffer *)buffer)->handle;
    if (!is_wk(h) || !gl_load()) {
        LOG("eglCreateImageKHR: buffer is not a wkgfx buffer");
        return NULL;
    }
    uint64_t id = buf_id(h);
    pthread_mutex_lock(&g_lock);
    struct bufinfo *b = buf_find(id, 0);
    void *image = b ? b->image : NULL;
    int dirty = b ? b->dirty : 0;
    if (image) {
        b->image_refs++;
        b->dirty = 0;
    }
    pthread_mutex_unlock(&g_lock);
    if (image) {
        if (dirty) {
            int borrowed = !real_eglGetCurrentContext();
            if (!borrowed || private_context_begin(dpy)) {
                refresh_image(h, image);
                if (borrowed) private_context_end(dpy);
            }
        }
        return image;
    }
    // A real driver needs no context for this (HWUI's uploader calls it on a thread with
    // none); the texture behind the image needs one, so borrow a private one then.
    EGLContext cur = real_eglGetCurrentContext();
    int borrowed = 0;
    if (!cur) {
        cur = private_context_begin(dpy);
        if (!cur) {
            LOG("eglCreateImageKHR(native buffer): no context");
            return NULL;
        }
        borrowed = 1;
    }
    GLuint tex = 0;
    gl.GenTextures(1, &tex);
    if (upload_pixels(h, tex, NULL)) {
        EGLint ia[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        image = real_eglCreateImageKHR(dpy, cur, EGL_GL_TEXTURE_2D_KHR, (EGLClientBuffer)(uintptr_t)tex, ia);
    }
    // The image keeps the texture's storage alive; the name itself is not needed.
    gl.DeleteTextures(1, &tex);
    if (borrowed) private_context_end(dpy);
    if (!image) {
        LOG("eglCreateImageKHR(GL_TEXTURE_2D) failed");
        return NULL;
    }
    pthread_mutex_lock(&g_lock);
    b = buf_find(id, 1);
    if (b && !b->image) {
        b->image = image;
        b->dpy = dpy;
        b->image_refs = 1;
        b->dirty = 0;
        if (b->handles <= 0) b->handles = 1; // a buffer this process never imported
        image = b->image;
    }
    pthread_mutex_unlock(&g_lock);
    return image;
}

EXPORT EGLBoolean eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image) {
    REAL(eglDestroyImageKHR, EGLBoolean, EGLDisplay, EGLImageKHR);
    pthread_mutex_lock(&g_lock);
    for (struct bufinfo *b = g_bufs; b; b = b->next) {
        if (image && b->image == image) {
            // Kept until the buffer itself is freed: another context may make an image
            // of the same buffer later and must see the same pixels.
            if (b->image_refs > 0) b->image_refs--;
            pthread_mutex_unlock(&g_lock);
            return EGL_TRUE;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return real_eglDestroyImageKHR(dpy, image);
}

// --- Window surfaces that are not the screen -------------------------------------------

struct offscreen {
    EGLSurface surface;
    ANativeWindow *win;
    int w, h;
    struct offscreen *next;
};
static struct offscreen *g_offscreen;
static void *g_tmp;
static size_t g_tmp_size;

static int is_screen_window(void *win) {
    // WKGFX_PRESENT is android::Surface* (Surface.mNativeObject). Its ANativeWindow base
    // follows the RefBase part (vtable pointer + mRefs), 16 bytes in.
    const char *e = getenv("WKGFX_PRESENT");
    if (!e || !*e) return 0;
    uintptr_t surface = (uintptr_t)strtoull(e, NULL, 16);
    return (uintptr_t)win == surface + 16 || (uintptr_t)win == surface;
}

static struct offscreen *offscreen_find(EGLSurface s, int remove) {
    pthread_mutex_lock(&g_lock);
    struct offscreen *found = NULL;
    for (struct offscreen **pp = &g_offscreen; *pp; pp = &(*pp)->next) {
        if ((*pp)->surface == s) {
            found = *pp;
            if (remove) *pp = found->next;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

EXPORT EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, void *native, const EGLint *attribs) {
    REAL(eglCreateWindowSurface, EGLSurface, EGLDisplay, EGLConfig, void *, const EGLint *);
    REAL(eglCreatePbufferSurface, EGLSurface, EGLDisplay, EGLConfig, const EGLint *);
    ANativeWindow *win = native;
    if (!win || is_screen_window(win) || win->common.magic != (int)WINDOW_MAGIC)
        return real_eglCreateWindowSurface(dpy, config, native, attribs);
    int err = win->perform(win, NATIVE_WINDOW_API_CONNECT, NATIVE_WINDOW_API_EGL);
    if (err != 0) {
        // Not a buffer queue this process can drive (e.g. a SurfaceView with no real
        // compositor behind it): draw it to the screen as before.
        return real_eglCreateWindowSurface(dpy, config, native, attribs);
    }
    int w = 0, h = 0;
    win->query(win, NATIVE_WINDOW_DEFAULT_WIDTH, &w);
    win->query(win, NATIVE_WINDOW_DEFAULT_HEIGHT, &h);
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;
    if (getenv("WKGFX_DEBUG")) {
        const char *e = getenv("WKGFX_PRESENT");
        LOG("offscreen window %p %dx%d (screen %s)", (void *)win, w, h, e ? e : "unset");
    }
    win->perform(win, NATIVE_WINDOW_SET_BUFFERS_FORMAT, FMT_RGBA_8888);
    win->perform(win, NATIVE_WINDOW_SET_USAGE, 0x300 /* HW_RENDER | HW_TEXTURE */);
    EGLint pa[] = {EGL_WIDTH, w, EGL_HEIGHT, h, WK_EGL_OFFSCREEN, 1, EGL_NONE};
    EGLSurface s = real_eglCreatePbufferSurface(dpy, config, pa);
    if (!s) {
        win->perform(win, NATIVE_WINDOW_API_DISCONNECT, NATIVE_WINDOW_API_EGL);
        return NULL;
    }
    struct offscreen *o = calloc(1, sizeof *o);
    if (!o) return s;
    o->surface = s;
    o->win = win;
    o->w = w;
    o->h = h;
    win->common.incRef(&win->common);
    pthread_mutex_lock(&g_lock);
    o->next = g_offscreen;
    g_offscreen = o;
    pthread_mutex_unlock(&g_lock);
    return s;
}

EXPORT EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface s) {
    REAL(eglDestroySurface, EGLBoolean, EGLDisplay, EGLSurface);
    struct offscreen *o = offscreen_find(s, 1);
    EGLBoolean r = real_eglDestroySurface(dpy, s);
    if (o) {
        o->win->perform(o->win, NATIVE_WINDOW_API_DISCONNECT, NATIVE_WINDOW_API_EGL);
        o->win->common.decRef(&o->win->common);
        free(o);
    }
    return r;
}

// Read the offscreen surface back into a buffer of its window and queue it.
static EGLBoolean offscreen_swap(struct offscreen *o) {
    if (!gl_load()) return EGL_TRUE;
    ANativeWindow *win = o->win;
    ANativeWindowBuffer *b = NULL;
    int fence = -1;
    int err = win->dequeueBuffer(win, &b, &fence);
    if (err != 0 || !b) {
        LOG("offscreen swap: dequeueBuffer failed (%d)", err);
        return EGL_TRUE;
    }
    if (fence >= 0) close(fence);
    const native_handle_t *h = b->handle;
    uint8_t *dst = is_wk(h) ? map_handle(h, NULL) : NULL;
    int fmt = is_wk(h) ? hi(h, I_FORMAT) : 0;
    if (!dst || (fmt != FMT_RGBA_8888 && fmt != FMT_RGBX_8888)) {
        LOG("offscreen swap: cannot write buffer (format %#x)", fmt);
        win->cancelBuffer(win, b, -1);
        return EGL_TRUE;
    }
    int w = b->width < o->w ? b->width : o->w;
    int ht = b->height < o->h ? b->height : o->h;
    size_t row = (size_t)w * 4, need = row * ht;
    pthread_mutex_lock(&g_lock);
    if (g_tmp_size < need) {
        free(g_tmp);
        g_tmp = malloc(need);
        g_tmp_size = g_tmp ? need : 0;
    }
    uint8_t *tmp = g_tmp;
    if (tmp) {
        int es3 = gl_es3();
        GLint fb = 0, align = 4, rowlen = 0, skiprows = 0, skippix = 0, pack_buf = 0;
        gl.GetIntegerv(es3 ? GL_READ_FRAMEBUFFER_BINDING : GL_FRAMEBUFFER_BINDING, &fb);
        gl.GetIntegerv(GL_PACK_ALIGNMENT, &align);
        gl.BindFramebuffer(es3 ? GL_READ_FRAMEBUFFER : GL_FRAMEBUFFER, 0);
        gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
        if (es3) {
            gl.GetIntegerv(GL_PACK_ROW_LENGTH, &rowlen);
            gl.GetIntegerv(GL_PACK_SKIP_ROWS, &skiprows);
            gl.GetIntegerv(GL_PACK_SKIP_PIXELS, &skippix);
            gl.GetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buf);
            gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            gl.PixelStorei(GL_PACK_ROW_LENGTH, 0);
            gl.PixelStorei(GL_PACK_SKIP_ROWS, 0);
            gl.PixelStorei(GL_PACK_SKIP_PIXELS, 0);
        }
        gl.ReadPixels(0, 0, w, ht, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
        gl.BindFramebuffer(es3 ? GL_READ_FRAMEBUFFER : GL_FRAMEBUFFER, (GLuint)fb);
        gl.PixelStorei(GL_PACK_ALIGNMENT, align);
        if (es3) {
            gl.PixelStorei(GL_PACK_ROW_LENGTH, rowlen);
            gl.PixelStorei(GL_PACK_SKIP_ROWS, skiprows);
            gl.PixelStorei(GL_PACK_SKIP_PIXELS, skippix);
            gl.BindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buf);
        }
        // GL rows are bottom-up; buffers are top-down.
        size_t dstride = (size_t)hi(h, I_STRIDE) * 4;
        for (int y = 0; y < ht; y++) memcpy(dst + dstride * y, tmp + row * (ht - 1 - y), row);
    }
    struct bufinfo *bi = buf_find(buf_id(h), 0);
    void *image = bi ? bi->image : NULL;
    if (bi) bi->dirty = 0;
    pthread_mutex_unlock(&g_lock);
    if (image) refresh_image(h, image);
    win->queueBuffer(win, b, -1);
    return EGL_TRUE;
}

EXPORT EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface s) {
    REAL(eglSwapBuffers, EGLBoolean, EGLDisplay, EGLSurface);
    struct offscreen *o = offscreen_find(s, 0);
    return o ? offscreen_swap(o) : real_eglSwapBuffers(dpy, s);
}

EXPORT EGLBoolean eglSwapBuffersWithDamageKHR(EGLDisplay dpy, EGLSurface s, EGLint *rects, EGLint n) {
    REAL(eglSwapBuffersWithDamageKHR, EGLBoolean, EGLDisplay, EGLSurface, EGLint *, EGLint);
    struct offscreen *o = offscreen_find(s, 0);
    return o ? offscreen_swap(o) : real_eglSwapBuffersWithDamageKHR(dpy, s, rects, n);
}
