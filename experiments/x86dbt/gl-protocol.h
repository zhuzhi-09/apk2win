// What the guest's OpenGL ES driver (gl-driver.c) and the display helper (linux_gl.inc) share.
//
// Every guest thread that draws has a ring of commands, which a thread of the helper works off, so
// that the current context, errors and so on are per thread as they should be. A command is
// {function, bytes}, the arguments as 64 bits each, and the data they point to. A pointer takes two:
//   to the function:   0, 0 = NULL;  offset in the command, length | GL_INLINE;
//                      guest address, length | GL_REMOTE (the helper reads it; the guest waits);
//                      value, GL_RAW = pass as it is (an offset in a buffer object)
//   from the function: guest address, room (| GL_REMOTE: the helper writes there itself)
#pragma once
#define GL_INLINE (1ull << 62)
#define GL_REMOTE (1ull << 63)
#define GL_RAW (~0ull)
#define GL_LEN(x) ((x) & ~(GL_INLINE | GL_REMOTE))
#define GL_SYNC 0x80000000u   // with the function: the guest waits for the reply
#define GL_SKIP 0x7FFFFFFFu   // nothing until the end of the ring
#define GL_BIG 32768          // longer data is not copied through the ring
#define GL_RING (256 * 1024)
#define GL_REPLY (128 * 1024)

typedef struct {
    volatile unsigned head, tail;     // bytes written and used, which only grow
    volatile unsigned sleeping;       // the helper waits for its event
    volatile unsigned waiting;        // the guest does
    volatile unsigned done;           // replies given
    volatile unsigned dead;           // the helper gave up on this one
    unsigned long long ret;           // of the last function
    unsigned long long host_ev, guest_ev, helper; // handles of the guest's process
    char pad[4096 - 56];
    unsigned char reply[GL_REPLY];    // for each pointer from the function: {length, offset of the next}, data
    unsigned char data[GL_RING];
} GlRing;

typedef struct { unsigned long long id, handle, size; } GlShare; // syscall 0x774D

enum {
    GLC_CREATE_CONTEXT = 1000, // share, version -> context
    GLC_DESTROY_CONTEXT,
    GLC_MAKE_CURRENT,          // context, draw, read -> ok
    GLC_CREATE_SURFACE,        // width, height (0: of a window), 1: with depth and stencil, 2: and 4 samples -> surface
    GLC_DESTROY_SURFACE,
    GLC_SURFACE_SIZE,          // surface, width, height: of the window -> ok
    GLC_SURFACE_BUFFER,        // surface, buffer: one of the window's
    GLC_SURFACE_FORGET,        // surface, buffer
    GLC_SWAP,                  // surface, buffer: the picture goes into it
    GLC_FLUSH,                 // everything so far is on its way, and in memory if the CPU reads it
    GLC_IMPORT,                // id, handle, size, width, height, stride, format, usage; of a video: where U and V are, bytes of a row, of a row of those, from one to the next -> ok
    GLC_RELEASE,               // id
    GLC_IMAGE_TARGET,          // target, buffer id, image, is a renderbuffer
    GLC_CREATE_IMAGE,          // target, name, level -> image
    GLC_DESTROY_IMAGE,
    GLC_ATTRIB,                // index, size, type, normalized, stride, integer, offset
    GLC_ATTRIB_DATA,           // index, size, type, normalized, stride, integer, first, array buffer, data
    GLC_READ_BUFFER,           // target, offset, length, out
    GLC_WRITE_BUFFER,          // target, offset, length, access, data
    GLC_READ_PIXELS,           // x, y, width, height, format, type, raw pointer, out
    GLC_STRING,                // name, out
    GLC_BYE,
};
