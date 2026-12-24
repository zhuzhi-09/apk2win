// Android's native bridge for apps with arm64 code: Berberis with the backend of Digitalis, and what that leaves out.
//
// Such an app runs as aarch64: "os.arch" and uname say so, and its libraries are for arm64-v8a. Up to some version ART
// also gave it Build.CPU_ABI and Build.SUPPORTED_ABIS to match ("values required by the apps running with native
// bridge", SetupEnvironment in native_bridge.cc of AOSP). Android 16 has only os.arch left of that, so the app found
// x86_64 first in the list, and took its x86 parts, if it had any. Here the two agree again. Apps with x86 code never
// get here. Everything else goes to Berberis as it is.
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

struct RuntimeValues { const char *os_arch, *cpu_abi, *cpu_abi2; const char **supported_abis; int32_t abi_count; };
struct Callbacks { // NativeBridgeCallbacks: a version, then functions; more with each version
    uint32_t version;
    bool (*initialize)(const void *runtime, const char *private_dir, const char *isa);
    void *loadLibrary, *getTrampoline, *isSupported;
    const struct RuntimeValues *(*getAppEnv)(const char *isa);
    void *more[26];
};
enum { FUNCTIONS = 21 }; // in version 8

__attribute__((visibility("default"))) struct Callbacks NativeBridgeItf;
static const struct RuntimeValues *(*their_env)(const char *);
static bool (*their_initialize)(const void *, const char *, const char *);

static const struct RuntimeValues *app_env(const char *isa) {
    static const char *abis[] = {"arm64-v8a"};
    static struct RuntimeValues arm64 = {"aarch64", "arm64-v8a", "", abis, 1};
    if (isa && !strcmp(isa, "arm64")) return &arm64;
    return their_env ? their_env(isa) : NULL;
}

static void set_list(JNIEnv *e, jclass build, const char *field) {
    jfieldID f = (*e)->GetStaticFieldID(e, build, field, "[Ljava/lang/String;");
    jobjectArray a = f ? (*e)->NewObjectArray(e, 1, (*e)->FindClass(e, "java/lang/String"), (*e)->NewStringUTF(e, "arm64-v8a")) : NULL;
    if (a) (*e)->SetStaticObjectField(e, build, f, a);
}
static void set_text(JNIEnv *e, jclass build, const char *field, const char *value) {
    jfieldID f = (*e)->GetStaticFieldID(e, build, field, "Ljava/lang/String;");
    if (f) (*e)->SetStaticObjectField(e, build, f, (*e)->NewStringUTF(e, value));
}
static bool initialize(const void *runtime, const char *private_dir, const char *isa) { // in the app's process, before any of its code
    bool ok = their_initialize(runtime, private_dir, isa);
    jint (*vms)(JavaVM **, jsize, jsize *) = dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
    void *art = vms ? NULL : dlopen("libart.so", RTLD_NOLOAD);
    if (art) vms = dlsym(art, "JNI_GetCreatedJavaVMs");
    JavaVM *vm = NULL;
    JNIEnv *e = NULL;
    jsize n = 0;
    if (!ok || !isa || strcmp(isa, "arm64") || !vms || vms(&vm, 1, &n) || !n || (*vm)->GetEnv(vm, (void **)&e, JNI_VERSION_1_6)) {
        __android_log_print(ANDROID_LOG_WARN, "x86dbt-bridge", "started for %s: %d; cannot reach the runtime: %d", isa, ok, !e);
        return ok;
    }
    if ((*e)->PushLocalFrame(e, 32)) return ok;
    jclass build = (*e)->FindClass(e, "android/os/Build");
    if (build) {
        set_text(e, build, "CPU_ABI", "arm64-v8a");
        set_text(e, build, "CPU_ABI2", "");
        set_list(e, build, "SUPPORTED_ABIS");
        set_list(e, build, "SUPPORTED_64_BIT_ABIS");
    }
    if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
    (*e)->PopLocalFrame(e, NULL);
    return ok;
}

__attribute__((constructor)) static void begin(void) {
    void *lib = dlopen("libberberis_arm64.so", RTLD_LAZY);
    const struct Callbacks *theirs = lib ? dlsym(lib, "NativeBridgeItf") : NULL;
    if (!theirs) { __android_log_print(ANDROID_LOG_ERROR, "x86dbt-bridge", "no translator for arm64: %s", dlerror()); return; }
    memcpy(&NativeBridgeItf, theirs, sizeof(void *) * (1 + FUNCTIONS));
    their_env = theirs->getAppEnv;
    NativeBridgeItf.getAppEnv = app_env;
    their_initialize = theirs->initialize;
    NativeBridgeItf.initialize = initialize;
}
