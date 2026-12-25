// Stands in for apexd. The real one mounts the module files; ours are unpacked in /apex already
// (tools/extract-android16-rootfs.py), so all there is to do is to say which there are:
// /apex/apex-info-list.xml, and the binder service "apexservice" (IApexService.aidl).
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "apexd", __VA_ARGS__)
// The methods in the order of the interface.
enum { SUBMIT_STAGED = 1, MARK_READY, MARK_SUCCESSFUL, GET_SESSIONS, GET_STAGED_SESSION, GET_STAGED_INFOS, GET_ACTIVE, GET_ALL };
static struct Module { char name[128], path[192]; long long version; bool vendor; } mods[128];
static int count;

// apex_manifest.pb: field 1 is the name, field 2 the version.
static bool read_manifest(struct Module *m, const char *path) {
    unsigned char b[4096];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b, f), i = 0;
    fclose(f);
    while (i < n) {
        unsigned long long tag = 0, v = 0;
        for (int s = 0; i < n; s += 7) { tag |= (unsigned long long)(b[i] & 127) << s; if (!(b[i++] & 128)) break; }
        for (int s = 0; i < n; s += 7) { v |= (unsigned long long)(b[i] & 127) << s; if (!(b[i++] & 128)) break; }
        if ((tag & 7) == 2) {
            if (v > n - i) break;
            if (tag >> 3 == 1) snprintf(m->name, sizeof m->name, "%.*s", (int)v, (char *)b + i);
            i += v;
        } else if (tag & 7) break;
        else if (tag >> 3 == 2) m->version = (long long)v;
    }
    return m->name[0] != 0;
}
static void find_modules(void) {
    DIR *d = opendir("/apex");
    struct dirent *e;
    char p[300];
    while (d && (e = readdir(d)) && count < 128) {
        struct Module *m = &mods[count];
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "/apex/%s/apex_manifest.pb", e->d_name);
        snprintf(m->path, sizeof m->path, "/system/apex/%s.apex", e->d_name);
        m->vendor = access(m->path, R_OK) != 0;
        if (m->vendor) snprintf(m->path, sizeof m->path, "/vendor/apex/%s.apex", e->d_name);
        if (!access(m->path, R_OK) && read_manifest(m, p)) count++;
    }
    if (d) closedir(d);
    FILE *f = fopen("/apex/apex-info-list.xml", "w");
    if (!f) return;
    fputs("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<apex-info-list>\n", f);
    for (int i = 0; i < count; i++)
        fprintf(f, "    <apex-info moduleName=\"%s\" modulePath=\"%s\" preinstalledModulePath=\"%s\" versionCode=\"%lld\" versionName=\"\" isFactory=\"true\" isActive=\"true\" lastUpdateMillis=\"1230768000\" provideSharedApexLibs=\"false\" partition=\"%s\"/>\n",
                mods[i].name, mods[i].path, mods[i].path, mods[i].version, mods[i].vendor ? "VENDOR" : "SYSTEM");
    fputs("</apex-info-list>\n", f);
    fclose(f);
}

static void put_string(AParcel *p, const char *s) { AParcel_writeString(p, s, (int)strlen(s)); }
static void put_modules(AParcel *p) {
    AParcel_writeInt32(p, count);
    for (int i = 0; i < count; i++) {
        AParcel_writeInt32(p, 1); // not null
        int start = AParcel_getDataPosition(p);
        AParcel_writeInt32(p, 0); // the size, see below
        put_string(p, mods[i].name);
        put_string(p, mods[i].path);
        put_string(p, mods[i].path);
        AParcel_writeInt64(p, mods[i].version);
        put_string(p, "");
        AParcel_writeBool(p, true); // isFactory
        AParcel_writeBool(p, true); // isActive
        AParcel_writeBool(p, false); // hasClassPathJars
        AParcel_writeBool(p, false); // activeApexChanged
        AParcel_writeInt32(p, mods[i].vendor ? 3 : 0); // partition
        int end = AParcel_getDataPosition(p);
        AParcel_setDataPosition(p, start);
        AParcel_writeInt32(p, end - start);
        AParcel_setDataPosition(p, end);
    }
}
static binder_status_t on_call(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b; (void)in;
    LOG("call %u", code);
    AStatus *ok = AStatus_newOk();
    AParcel_writeStatusHeader(out, ok);
    AStatus_delete(ok);
    if (code == GET_ACTIVE || code == GET_ALL) put_modules(out);
    else if (code == GET_SESSIONS || code == GET_STAGED_INFOS) AParcel_writeInt32(out, 0);
    return STATUS_OK;
}
static void *on_create(void *a) { return a; }
static void on_destroy(void *a) { (void)a; }

int main(int argc, char **argv) {
    find_modules();
    if (argc > 1 && !strcmp(argv[1], "list")) return 0; // only the file, for the first start: servicemanager reads it before this service runs
    LOG("%d modules", count);
    void *lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (!lib) { LOG("%s", dlerror()); return 1; }
    int (*add)(AIBinder *, const char *) = (int (*)(AIBinder *, const char *))dlsym(lib, "AServiceManager_addService");
    void (*join)(void) = (void (*)(void))dlsym(lib, "ABinderProcess_joinThreadPool");
    AIBinder_Class *c = AIBinder_Class_define("android.apex.IApexService", on_create, on_destroy, on_call);
    AIBinder *b = AIBinder_new(c, NULL);
    int r = add(b, "apexservice");
    if (r) { LOG("addService: %d", r); return 1; }
    join();
    return 0;
}
