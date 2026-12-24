// For x86dbt.Windows: hands a picture of a display to the window's process, see linux_windows.inc. No copy is made:
// the kernel (dbt.exe) gets the descriptor of the buffer, and knows by its number which texture that is.
#include <android/hardware_buffer.h>
#include <android/hardware_buffer_jni.h>
#include <dlfcn.h>
#include <jni.h>
#include <sys/ioctl.h>

typedef struct { int version, numFds, numInts, data[]; } NativeHandle;
JNIEXPORT jboolean JNICALL Java_x86dbt_Windows_present(JNIEnv *env, jclass c, jint link, jint display, jobject picture) {
    static const NativeHandle *(*handle_of)(const AHardwareBuffer *);
    if (!handle_of) handle_of = dlsym(RTLD_DEFAULT, "AHardwareBuffer_getNativeHandle");
    AHardwareBuffer *b = AHardwareBuffer_fromHardwareBuffer(env, picture);
    if (!b || !handle_of) return JNI_FALSE;
    const NativeHandle *h = handle_of(b);
    AHardwareBuffer_Desc d;
    AHardwareBuffer_describe(b, &d);
    int a[6] = {display, h && h->numFds ? h->data[0] : -1, (int)d.width, (int)d.height, (int)d.stride, (int)d.format};
    return ioctl(link, 0x5801, a) == 0;
}
