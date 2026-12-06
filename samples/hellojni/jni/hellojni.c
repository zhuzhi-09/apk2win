#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>

#define TAG "hellojni"

JNIEXPORT jstring JNICALL
Java_com_example_hellojni_MainActivity_stringFromJNI(JNIEnv *env, jobject thiz) {
    char buf[128];
    snprintf(buf, sizeof buf, "Hello from arm64 native code! (%s, %d-bit)", "aarch64", (int) (sizeof(void *) * 8));
    return (*env)->NewStringUTF(env, buf);
}

static jint native_add(JNIEnv *env, jclass clazz, jint a, jint b) {
    return a + b;
}

JNIEXPORT jstring JNICALL
Java_com_example_hellojni_MainActivity_reverse(JNIEnv *env, jclass clazz, jstring s) {
    const char *in = (*env)->GetStringUTFChars(env, s, NULL);
    size_t n = strlen(in);
    char *out = malloc(n + 1);
    for (size_t i = 0; i < n; i++) out[i] = in[n - 1 - i];
    out[n] = 0;
    (*env)->ReleaseStringUTFChars(env, s, in);
    jstring result = (*env)->NewStringUTF(env, out);
    free(out);
    return result;
}

static long long fib(int n) {
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

JNIEXPORT jlong JNICALL
Java_com_example_hellojni_MainActivity_fib(JNIEnv *env, jclass clazz, jint n) {
    return fib(n);
}

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    JNIEnv *env;
    if ((*vm)->GetEnv(vm, (void **) &env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass cls = (*env)->FindClass(env, "com/example/hellojni/MainActivity");
    if (cls == NULL) return JNI_ERR;
    static const JNINativeMethod methods[] = {
        {"add", "(II)I", (void *) native_add},
    };
    if ((*env)->RegisterNatives(env, cls, methods, 1) != 0) return JNI_ERR;
    __android_log_print(ANDROID_LOG_INFO, TAG, "JNI_OnLoad: registered %d method(s)", 1);
    return JNI_VERSION_1_6;
}
