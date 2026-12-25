// Tests gl-driver.c and linux_gl.inc without the rest of Android: draws, and looks at the pixels.
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int bad, all;
static void check(const char *what, int ok) { all++; if (!ok) { bad++; printf("FAILED: %s\n", what); } }
static void *lib;
#define F(name) ((__typeof__(&name))dlsym(lib, #name))
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static GLuint program(void) {
    const char *v[] = {"#version 300 es\n", "in vec2 p; in vec4 c; out vec4 k; void main() { gl_Position = vec4(p, 0, 1); k = c; }"}, *f = "#version 300 es\nprecision mediump float; in vec4 k; uniform vec4 u; out vec4 o; void main() { o = k * u; }";
    GLuint p = F(glCreateProgram)(), s = F(glCreateShader)(GL_VERTEX_SHADER), t = F(glCreateShader)(GL_FRAGMENT_SHADER);
    GLint len[2] = {-1, (GLint)strlen(v[1])}, ok = 0, n = 0;
    char log[200] = "";
    F(glShaderSource)(s, 2, v, len); F(glShaderSource)(t, 1, &f, NULL);
    F(glCompileShader)(s); F(glCompileShader)(t);
    F(glGetShaderiv)(s, GL_COMPILE_STATUS, &ok);
    F(glGetShaderInfoLog)(s, sizeof log, &n, log);
    check("shader compiled", ok);
    if (!ok) puts(log);
    F(glAttachShader)(p, s); F(glAttachShader)(p, t);
    F(glBindAttribLocation)(p, 0, "p"); F(glBindAttribLocation)(p, 1, "c");
    F(glLinkProgram)(p);
    F(glGetProgramiv)(p, GL_LINK_STATUS, &ok);
    check("program linked", ok);
    return p;
}
static unsigned pixel(int x, int y) { unsigned v = 0; F(glReadPixels)(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &v); return v; }
static const float square[] = {-1, -1, 1, -1, -1, 1, 1, 1};
static const unsigned char colours[] = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
static EGLConfig cfg;
static void *in_thread(void *share) { // its own context, the same objects
    EGLDisplay d = F(eglGetDisplay)(EGL_DEFAULT_DISPLAY);
    EGLint a[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext x = F(eglCreateContext)(d, cfg, share, a);
    if (!x || !F(eglMakeCurrent)(d, NULL, NULL, x)) return "no context";
    GLuint t;
    F(glGenTextures)(1, &t);
    F(glBindTexture)(GL_TEXTURE_2D, t);
    F(glFinish)();
    F(eglMakeCurrent)(d, NULL, NULL, NULL);
    F(eglDestroyContext)(d, x);
    return NULL;
}
int main(void) {
    lib = dlopen("/vendor/lib64/egl/libGLES_x86dbt.so", RTLD_NOW);
    if (!lib) { printf("%s\n", dlerror()); return 1; }
    EGLDisplay d = F(eglGetDisplay)(EGL_DEFAULT_DISPLAY);
    EGLint n = 0, want[] = {EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_STENCIL_SIZE, 8, EGL_NONE}, ca[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, sa[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
    if (!F(eglInitialize)(d, NULL, NULL)) { printf("no graphics card\n"); return 1; }
    F(eglChooseConfig)(d, want, &cfg, 1, &n);
    EGLContext x = F(eglCreateContext)(d, cfg, NULL, ca);
    EGLSurface s = F(eglCreatePbufferSurface)(d, cfg, sa);
    check("current", x && s && F(eglMakeCurrent)(d, s, s, x));
    printf("%s, %s\n", F(glGetString)(GL_RENDERER), F(glGetString)(GL_VERSION));
    GLint count = 0, view[4] = {0};
    F(glGetIntegerv)(GL_NUM_EXTENSIONS, &count);
    check("extensions", count > 10 && F(glGetStringi)(GL_EXTENSIONS, 0) && strstr((const char *)F(glGetString)(GL_EXTENSIONS), "GL_OES_EGL_image "));
    F(glGetIntegerv)(GL_VIEWPORT, view);
    check("viewport", view[2] == 64 && view[3] == 64);

    GLuint p = program();
    F(glUseProgram)(p);
    GLint u = F(glGetUniformLocation)(p, "u");
    F(glUniform4f)(u, 1, 1, 1, 1);
    F(glEnableVertexAttribArray)(0); F(glEnableVertexAttribArray)(1);
    F(glVertexAttribPointer)(0, 2, GL_FLOAT, GL_FALSE, 0, square);
    F(glVertexAttribPointer)(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, colours);
    F(glDrawArrays)(GL_TRIANGLE_STRIP, 0, 4);
    check("arrays in memory", pixel(5, 5) == 0xFF0000FF);
    static const unsigned short idx[] = {0, 1, 2, 3};
    F(glUniform4fv)(u, 1, (float[]){0.5f, 1, 1, 1});
    F(glDrawElements)(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, idx);
    check("indices in memory", (pixel(5, 5) & 0xFFFFFF) == 0x80 || (pixel(5, 5) & 0xFFFFFF) == 0x7F);
    GLuint b[2];
    F(glGenBuffers)(2, b);
    F(glBindBuffer)(GL_ARRAY_BUFFER, b[0]);
    F(glBufferData)(GL_ARRAY_BUFFER, sizeof square + 16, NULL, GL_DYNAMIC_DRAW);
    F(glBufferSubData)(GL_ARRAY_BUFFER, 0, sizeof square, square);
    unsigned *m = F(glMapBufferRange)(GL_ARRAY_BUFFER, sizeof square, 16, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
    for (int i = 0; m && i < 4; i++) m[i] = 0xFF00FF00;
    check("unmapped", m && F(glUnmapBuffer)(GL_ARRAY_BUFFER));
    F(glVertexAttribPointer)(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    F(glVertexAttribPointer)(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, (void *)sizeof square);
    F(glBindBuffer)(GL_ELEMENT_ARRAY_BUFFER, b[1]);
    F(glBufferData)(GL_ELEMENT_ARRAY_BUFFER, sizeof idx, idx, GL_STATIC_DRAW);
    F(glDrawElements)(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, NULL);
    check("buffers", pixel(5, 5) == 0xFF00FF00);
    m = F(glMapBufferRange)(GL_ARRAY_BUFFER, sizeof square, 16, GL_MAP_READ_BIT);
    check("buffer read", m && m[3] == 0xFF00FF00);
    F(glUnmapBuffer)(GL_ARRAY_BUFFER);
    static const unsigned short halves[] = {0xBC00, 0xBC00, 0x3C00, 0xBC00, 0xBC00, 0x3C00, 0x3C00, 0x3C00}; // the square again
    F(glBufferSubData)(GL_ARRAY_BUFFER, 0, sizeof halves, halves);
    F(glVertexAttribPointer)(0, 2, 0x8D61, GL_FALSE, 0, NULL); // GL_HALF_FLOAT_OES, which Minecraft uses
    F(glClear)(GL_COLOR_BUFFER_BIT);
    unsigned before = pixel(5, 5);
    F(glDrawElements)(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, NULL);
    check("half floats by their older name", before != 0xFF00FF00 && pixel(5, 5) == 0xFF00FF00);

    { // a surface with samples has soft edges; Telegram and many games ask for one
        EGLint ws[] = {EGL_RED_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_SAMPLE_BUFFERS, 1, EGL_SAMPLES, 2, EGL_NONE}, v = 0;
        EGLConfig many = NULL;
        F(eglChooseConfig)(d, ws, &many, 1, &n);
        check("a config with samples", n == 1 && F(eglGetConfigAttrib)(d, many, EGL_SAMPLES, &v) && v == 4 && F(eglGetConfigAttrib)(d, cfg, EGL_SAMPLES, &v) && v == 0);
        EGLContext y = F(eglCreateContext)(d, many, NULL, ca);
        EGLSurface z = F(eglCreatePbufferSurface)(d, many, sa);
        check("current with samples", y && z && F(eglMakeCurrent)(d, z, z, y));
        F(glGetIntegerv)(GL_SAMPLES, &v);
        GLuint q = program();
        F(glUseProgram)(q);
        F(glUniform4f)(F(glGetUniformLocation)(q, "u"), 1, 1, 1, 1);
        F(glEnableVertexAttribArray)(0); F(glEnableVertexAttribArray)(1);
        F(glVertexAttribPointer)(0, 2, GL_FLOAT, GL_FALSE, 0, (float[]){-1, -1, 1, -0.9f, -1, 1});
        F(glVertexAttribPointer)(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, colours);
        F(glDrawArrays)(GL_TRIANGLES, 0, 3);
        int soft = 0;
        for (int i = 0; i < 64; i++) { int r = pixel(i, 1) & 255; soft += r > 20 && r < 235; }
        check("soft edges", v == 4 && soft && F(glGetError)() == GL_NO_ERROR);
        F(eglMakeCurrent)(d, s, s, x);
        F(eglDestroySurface)(d, z); F(eglDestroyContext)(d, y);
    }
    enum { W = 700, H = 500 }; // more than a ring holds, in both directions
    unsigned *big = malloc(W * H * 4), *back = calloc(W * H, 4);
    for (int i = 0; i < W * H; i++) big[i] = (unsigned)i * 2654435761u;
    GLuint t, f;
    F(glGenTextures)(1, &t);
    F(glBindTexture)(GL_TEXTURE_2D, t);
    F(glTexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, big);
    big[W * 7 + 3] = 0x12345678;
    F(glPixelStorei)(GL_UNPACK_ROW_LENGTH, W);
    F(glTexSubImage2D)(GL_TEXTURE_2D, 0, 3, 7, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, big + W * 7 + 3);
    F(glGenFramebuffers)(1, &f);
    F(glBindFramebuffer)(GL_FRAMEBUFFER, f);
    F(glFramebufferTexture2D)(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    check("framebuffer", F(glCheckFramebufferStatus)(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    F(glReadPixels)(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, back);
    check("large texture there and back", !memcmp(big, back, W * H * 4));
    check("no error so far", F(glGetError)() == GL_NO_ERROR);
    F(glEnable)(0xDEAD);
    check("an error", F(glGetError)() == GL_INVALID_ENUM);
    pthread_t th;
    void *r = "thread";
    pthread_create(&th, NULL, in_thread, x);
    pthread_join(th, &r);
    check("a context in another thread", !r);

    F(glBindFramebuffer)(GL_FRAMEBUFFER, 0);
    double t0 = now();
    for (int i = 0; i < 100000; i++) { F(glUniform4f)(u, 1, 1, 1, 1); F(glDrawArrays)(GL_TRIANGLE_STRIP, 0, 4); }
    F(glFinish)();
    double t1 = now();
    for (int i = 0; i < 5000; i++) F(glGetError)();
    printf("%.2f us for a uniform and a draw, %.1f us for a question\n", (t1 - t0) / 100, (now() - t1) / 5);
    F(eglMakeCurrent)(d, NULL, NULL, NULL);
    F(eglDestroySurface)(d, s);
    F(eglDestroyContext)(d, x);
    printf("%d of %d checks passed\n", all - bad, all);
    return bad != 0;
}
