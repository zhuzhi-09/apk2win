#define _GNU_SOURCE
// A small init for Android under dbt.exe. Static x86_64 Android.
//   android-init <service>...   makes the directories, reads the .rc files that Android comes with,
//                               starts the named services in this order, and later those that
//                               somebody asks for with "ctl.start". Runs until the session ends.
#include <dirent.h>
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_ARGS 32
typedef struct Service {
    struct Service *next;
    char *args[MAX_ARGS]; char *name;
    unsigned long long caps;
    int argc, uid, gid, oneshot, disabled, sockets, envs, fails, faces, files;
    char *file[4][2]; // opened for it: path, mode
    char *face[8]; // "aidl/<name>": started when somebody waits for this interface
    struct { char *name; int type, perm, passcred, uid, gid; } socket[6];
    char *env[8][2];
    pid_t pid;
    double started;
} Service;
static Service *services;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void say(const char *f, const char *a, long b) { char m[300]; int n = snprintf(m, sizeof m, f, a, b); write(2, m, n); }

static int id_of(const char *n) {
    if (n[0] >= '0' && n[0] <= '9') return atoi(n);
    struct passwd *p = getpwnam(n);
    return p ? (int)p->pw_uid : 0;
}
static char *expand(const char *s) { // ${prop} and ${prop:-default}
    char out[1024];
    int n = 0;
    while (*s && n < 1000) {
        if (s[0] == '$' && s[1] == '{') {
            const char *e = strchr(s, '}');
            if (!e) break;
            char key[128], val[PROP_VALUE_MAX] = "", *d;
            snprintf(key, sizeof key, "%.*s", (int)(e - s - 2), s + 2);
            if ((d = strstr(key, ":-"))) *d = 0;
            if (!__system_property_get(key, val) && d) snprintf(val, sizeof val, "%s", d + 2);
            n += snprintf(out + n, sizeof out - n, "%s", val);
            s = e + 1;
        } else out[n++] = *s++;
    }
    out[n] = 0;
    return strdup(out);
}
static void read_rc(const char *path) {
    FILE *f = fopen(path, "r");
    static char line[8192];
    Service *s = NULL;
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        for (size_t n; (n = strlen(line)) > 1 && line[n - 2] == '\\' && line[n - 1] == '\n';) if (!fgets(line + n - 2, sizeof line - n, f)) break;
        char *w[MAX_ARGS + 2], *save;
        int n = 0;
        for (char *t = strtok_r(line, " \t\r\n", &save); t && n < MAX_ARGS + 1; t = strtok_r(NULL, " \t\r\n", &save)) { if (*t == '#') break; w[n++] = t; }
        if (!n) continue;
        if (!strcmp(w[0], "on") || !strcmp(w[0], "import")) { s = NULL; continue; }
        if (!strcmp(w[0], "service") && n > 2) {
            s = calloc(1, sizeof *s);
            s->name = strdup(w[1]);
            for (int i = 2; i < n; i++) s->args[s->argc++] = strdup(w[i]);
            s->next = services;
            services = s;
            continue;
        }
        if (!s) continue;
        if (!strcmp(w[0], "user") && n > 1) s->uid = id_of(w[1]);
        else if (!strcmp(w[0], "group") && n > 1) s->gid = id_of(w[1]);
        else if (!strcmp(w[0], "capabilities")) {
            static const char *const names[] = {"CHOWN", "DAC_OVERRIDE", "DAC_READ_SEARCH", "FOWNER", "FSETID", "KILL", "SETGID", "SETUID", "SETPCAP", "LINUX_IMMUTABLE", "NET_BIND_SERVICE", "NET_BROADCAST", "NET_ADMIN", "NET_RAW",
                "IPC_LOCK", "IPC_OWNER", "SYS_MODULE", "SYS_RAWIO", "SYS_CHROOT", "SYS_PTRACE", "SYS_PACCT", "SYS_ADMIN", "SYS_BOOT", "SYS_NICE", "SYS_RESOURCE", "SYS_TIME", "SYS_TTY_CONFIG", "MKNOD", "LEASE", "AUDIT_WRITE", "AUDIT_CONTROL",
                "SETFCAP", "MAC_OVERRIDE", "MAC_ADMIN", "SYSLOG", "WAKE_ALARM", "BLOCK_SUSPEND", "AUDIT_READ", "PERFMON", "BPF", "CHECKPOINT_RESTORE"};
            for (int i = 1; i < n; i++) for (unsigned c = 0; c < sizeof names / sizeof *names; c++) if (!strcmp(w[i], names[c])) s->caps |= 1ull << c;
        }
        else if (!strcmp(w[0], "oneshot")) s->oneshot = 1;
        else if (!strcmp(w[0], "disabled")) s->disabled = 1;
        else if (!strcmp(w[0], "file") && n > 2 && s->files < 4) { s->file[s->files][0] = strdup(w[1]); s->file[s->files++][1] = strdup(w[2]); }
        else if (!strcmp(w[0], "interface") && n > 2 && s->faces < 8) asprintf(&s->face[s->faces++], "%s/%s", w[1], w[2]);
        else if (!strcmp(w[0], "setenv") && n > 2 && s->envs < 8) { s->env[s->envs][0] = strdup(w[1]); s->env[s->envs++][1] = strdup(w[2]); }
        else if (!strcmp(w[0], "socket") && n > 3 && s->sockets < 6) {
            int k = s->sockets++;
            s->socket[k].name = strdup(w[1]);
            s->socket[k].type = !strncmp(w[2], "dgram", 5) ? SOCK_DGRAM : !strncmp(w[2], "seqpacket", 9) ? SOCK_SEQPACKET : SOCK_STREAM;
            s->socket[k].perm = strtol(w[3], NULL, 8);
            s->socket[k].passcred = strstr(w[2], "+passcred") != NULL;
        }
    }
    fclose(f);
}
static void directories(const char *rc);
static void read_dir(const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    if (!d) return;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n > 3 && !strcmp(e->d_name + n - 3, ".rc")) { snprintf(p, sizeof p, "%s/%s", dir, e->d_name); directories(p); read_rc(p); }
    }
    closedir(d);
}
static void directories(const char *rc) { // its lines "mkdir <path> <mode>"
    FILE *f = fopen(rc, "r");
    char line[1024], path[256];
    unsigned mode;
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        int n = sscanf(line, " mkdir %255s %o", path, &mode);
        if (n >= 1 && path[0] == '/' && (strncmp(path, "/sys", 4) || !strncmp(path, "/sys/fs/cgroup", 14)) && strncmp(path, "/proc", 5) && !mkdir(path, 0755)) chmod(path, n == 2 ? mode : 0755);
    }
    fclose(f);
}
static void class_paths(void) { // lines "export NAME value"
    static char line[65536];
    if (access("/data/system/environ/classpath", R_OK)) {
        mkdir("/data/system/environ", 0775);
        pid_t k = fork();
        if (!k) { execl("/apex/com.android.sdkext/bin/derive_classpath", "derive_classpath", "/data/system/environ/classpath", NULL); _exit(1); }
        waitpid(k, NULL, 0);
    }
    FILE *f = fopen("/data/system/environ/classpath", "r");
    if (!f) { say("[init] no class paths\n", "", 0); return; }
    while (fgets(line, sizeof line, f)) {
        char *name = line + 7, *val;
        line[strcspn(line, "\n")] = 0;
        if (strncmp(line, "export ", 7) || !(val = strchr(name, ' '))) continue;
        *val++ = 0;
        setenv(name, val, 1);
    }
    fclose(f);
}

static void state(Service *s, const char *v) { char k[128]; snprintf(k, sizeof k, "init.svc.%s", s->name); __system_property_set(k, v); }
static void start(Service *s) {
    if (s->pid) return;
    s->started = now();
    pid_t k = fork();
    if (k) { s->pid = k; say("[init] %s is process %ld\n", s->name, k); state(s, "running"); return; }
    int null = open("/dev/null", O_RDWR);
    for (int i = 0; i < 3; i++) dup2(null, i);
    if (null > 2) close(null);
    for (int i = 0; i < s->sockets; i++) {
        struct sockaddr_un a = {.sun_family = AF_UNIX};
        char key[128], val[16];
        snprintf(a.sun_path, sizeof a.sun_path, "/dev/socket/%s", s->socket[i].name);
        int fd = socket(AF_UNIX, s->socket[i].type, 0);
        unlink(a.sun_path);
        if (s->socket[i].passcred) setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &(int){1}, sizeof(int));
        bind(fd, (struct sockaddr *)&a, sizeof a);
        snprintf(key, sizeof key, "ANDROID_SOCKET_%s", s->socket[i].name);
        snprintf(val, sizeof val, "%d", fd);
        setenv(key, val, 1);
    }
    for (int i = 0; i < s->files; i++) {
        char key[128], val[16];
        int fd = open(s->file[i][0], strchr(s->file[i][1], 'w') ? (strchr(s->file[i][1], 'r') ? O_RDWR : O_WRONLY) : O_RDONLY);
        snprintf(key, sizeof key, "ANDROID_FILE_%s", s->file[i][0]);
        for (char *c = key; *c; c++) if (!(*c >= '0' && *c <= '9') && !(*c >= 'a' && *c <= 'z') && !(*c >= 'A' && *c <= 'Z')) *c = '_';
        snprintf(val, sizeof val, "%d", fd);
        setenv(key, val, 1);
    }
    for (int i = 0; i < s->envs; i++) setenv(s->env[i][0], s->env[i][1], 1);
    char *args[MAX_ARGS + 1] = {0};
    int n = 0;
    for (int i = 0; i < s->argc; i++) {
        args[n++] = expand(s->args[i]);
        if (!strcmp(s->args[i], "-Xzygote")) {
            char *more = getenv("X86DBT_VM"), *save; // for debugging: "-Xgc:preverify -Xint"
            if (more) for (char *o = strtok_r(strdup(more), " ", &save); o && n < MAX_ARGS; o = strtok_r(NULL, " ", &save)) args[n++] = o;
        }
    }
    if (s->uid && s->caps) prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0);
    if (s->gid) setgid(s->gid);
    if (s->uid) setuid(s->uid);
    if (s->uid && s->caps) { // it keeps these although it is not root
        struct __user_cap_header_struct h = {_LINUX_CAPABILITY_VERSION_3, 0};
        struct __user_cap_data_struct d[2];
        for (int i = 0; i < 2; i++) d[i].effective = d[i].permitted = d[i].inheritable = (unsigned)(s->caps >> 32 * i);
        syscall(SYS_capset, &h, d);
        for (int c = 0; c < 41; c++) if (s->caps >> c & 1) prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, c, 0, 0);
    }
    execv(args[0], args);
    _exit(127);
}
static Service *find(const char *name);
// logd keeps what "adb logcat" shows. Without a debugger nobody reads it, so it runs with adbd only.
static void debugging(bool on) {
    Service *s = find("logd");
    if (!s) return;
    if (on) { if (!s->pid) start(s); }
    else if (s->pid) { s->disabled = 1; kill(s->pid, SIGKILL); __system_property_set("logd.ready", "false"); }
}
// Android has saved everything and asks for the power to go: "shutdown,..." or "reboot,...". The services get
// a moment to end; then this process does, and with it all others. android.ps1 starts anew after status 75.
static void power_off(const char *how) {
    say("[init] powerctl %s\n", how, 0);
    for (Service *s = services; s; s = s->next) { s->disabled = 1; if (s->pid && strcmp(s->name, "surfaceflinger")) kill(s->pid, SIGTERM); } // the picture stays until the end
    for (int i = 0; i < 20; i++) {
        int left = 0;
        for (pid_t k; (k = waitpid(-1, NULL, WNOHANG)) > 0;) for (Service *s = services; s; s = s->next) if (s->pid == k) s->pid = 0;
        for (Service *s = services; s; s = s->next) left += s->pid && strcmp(s->name, "surfaceflinger");
        if (!left) break;
        usleep(50000);
    }
    for (Service *s = services; s; s = s->next) if (s->pid && strcmp(s->name, "surfaceflinger")) say("[init] %s did not end\n", s->name, 0);
    exit(strncmp(how, "reboot", 6) ? 0 : 75);
}
static Service *find(const char *name) { for (Service *s = services; s; s = s->next) if (!strcmp(s->name, name)) return s; return NULL; }

int main(int argc, char **argv) {
    static const char *const roots[] = {"/mnt", "/storage", "/data", "/data_mirror", "/metadata", "/config", "/dev/socket", "/dev/input", "/sys/class", "/sys/class/net", "/sys/fs", "/sys/fs/cgroup", "/sys/fs/cgroup/apps", "/sys/fs/cgroup/system"};
    signal(SIGPIPE, SIG_IGN);
    umask(0);
    for (unsigned i = 0; i < sizeof roots / sizeof *roots; i++) mkdir(roots[i], 0755);
    directories("/system/etc/init/hw/init.rc");
    directories("/system/etc/init/hw/init.usb.rc");
    // As cgroups.json says. A new group gets the owner of the one above, and where the system server makes it (for the
    // isolated processes of web pages) it may not give it to root: it took that for fatal, and all of Android started again.
    static const char *const groups[] = {"/sys/fs/cgroup", "/sys/fs/cgroup/apps", "/sys/fs/cgroup/system"};
    for (unsigned i = 0; i < sizeof groups / sizeof *groups; i++) { chown(groups[i], 1000, 1000); chmod(groups[i], 0775); }
    DIR *old = opendir("/sys/fs/cgroup/apps"); // from the last time
    for (struct dirent *e; old && (e = readdir(old));) if (!strncmp(e->d_name, "uid_", 4)) { char p[300]; snprintf(p, sizeof p, "/sys/fs/cgroup/apps/%s", e->d_name); chown(p, 1000, 1000); }
    if (old) closedir(old);
    // What SELinux knows about these services; everything is allowed, but the managers complain at every call.
    static const char *const perms[] = {"add", "find", "list"};
    for (int c = 0; c < 2; c++) {
        char p[128];
        const char *name = c ? "hwservice_manager" : "service_manager";
        mkdir("/sys/fs/selinux", 0755);
        mkdir("/sys/fs/selinux/class", 0755);
        for (int i = -1; i < 4; i++) {
            if (i < 0) snprintf(p, sizeof p, "/sys/fs/selinux/class/%s", name), mkdir(p, 0755), strcat(p, "/perms"), mkdir(p, 0755);
            if (i < 0) continue;
            if (i == 3) snprintf(p, sizeof p, "/sys/fs/selinux/class/%s/index", name); else snprintf(p, sizeof p, "/sys/fs/selinux/class/%s/perms/%s", name, perms[i]);
            FILE *f = fopen(p, "w");
            if (f) { fprintf(f, "%d", i == 3 ? 130 + c : i + 1); fclose(f); }
        }
    }
    mkdir("/data/user", 0711);
    static const char *const user0[] = {"user_de", "system_ce", "system_de", "misc_ce", "misc_de", "vendor_ce", "vendor_de", "media", "storage_area", "misc/profiles/cur"}; // as "init_user0" does
    for (unsigned i = 0; i < sizeof user0 / sizeof *user0; i++) {
        char p[64];
        snprintf(p, sizeof p, "/data/%s", user0[i]);
        mkdir(p, 0771);
        strcat(p, "/0");
        mkdir(p, 0771);
    }
    // The data of the first user has two names. Android mounts the one on the other; here it is a link.
    mkdir("/data/data", 0771);
    struct stat st, st2;
    if (!lstat("/data/user/0", &st) && S_ISDIR(st.st_mode) && !stat("/data/data", &st2) && st.st_ino != st2.st_ino) // as it was until 12-24
        system("cd /data/user/0 && for n in * .[!.]*; do [ -e \"$n\" ] && mv \"$n\" /data/data/; done; cd /; rmdir /data/user/0");
    if (lstat("/data/user/0", &st)) symlink("/data/data", "/data/user/0");
    // Until 12-24 files had no owners, for which Android took the data of all apps for damaged and made them
    // anew at each start. They get their owners here once.
    if (!stat("/data/data", &st) && !st.st_uid) {
        FILE *f = fopen("/data/system/packages.list", "r"), *sh = popen("sh", "w"); // name uid ...
        char line[1024], name[256];
        int uid;
        if (sh) fputs("own() { for d in /data/data/$1 /data/user_de/0/$1 /data/misc/profiles/cur/0/$1; do [ -d $d ] && chown -R $2:$2 $d; done; }\n", sh);
        while (f && sh && fgets(line, sizeof line, f))
            if (sscanf(line, "%255[a-zA-Z0-9._] %d", name, &uid) == 2) fprintf(sh, "own %s %d\n", name, uid);
        if (f) fclose(f);
        if (sh) pclose(sh);
        system("chown 1000:1000 /data/data /data/user /data/user_de /data/user_de/0 /data/app /data/system /data/misc/profiles");
    }
    // What else is in the root of every device. The shared storage has a long way to its place on a phone, too.
    static const char *const links[][2] = {{"/storage/self/primary", "/sdcard"}, {"/storage/emulated/0", "/storage/self/primary"}, {"/storage/emulated/0", "/mnt/user/0/primary"}, {"/sys/kernel/debug", "/d"}, {"/system/bin/init", "/init"},
        {"/data/cache", "/cache"}, {"/data/user_de/0/com.android.shell/files/bugreports", "/bugreports"}, {"/dev/binderfs/binder", "/dev/binder"}, {"/dev/binderfs/hwbinder", "/dev/hwbinder"}, {"/dev/binderfs/vndbinder", "/dev/vndbinder"}};
    static const char *const more[] = {"/storage/self", "/storage/emulated", "/storage/emulated/0", "/mnt/user", "/mnt/user/0", "/mnt/media_rw", "/odm", "/odm/etc", "/oem", "/postinstall", "/debug_ramdisk", "/vendor_dlkm", "/data/cache", "/dev/pts", "/dev/block", "/dev/cpuset", "/dev/cpuset/top-app",
        "/dev/cpuset/foreground", "/dev/cpuset/background", "/dev/cpuset/system-background", "/dev/cpuset/restricted", "/dev/cpuset/camera-daemon", "/dev/cpuset/foreground_window", "/dev/cpuctl", "/dev/cpuctl/top-app", "/dev/cpuctl/foreground", "/dev/cpuctl/background", "/dev/cpuctl/system-background",
        "/dev/cpuctl/system", "/dev/cpuctl/dex2oat", "/dev/cpuctl/rt", "/dev/cpuctl/foreground_window", "/dev/cpuctl/nnapi-hal", "/dev/cpuctl/camera-daemon", "/dev/memcg", "/dev/memcg/apps", "/dev/blkio", "/dev/blkio/background", "/sys/block", "/sys/bus", "/sys/module", "/sys/power", "/sys/firmware", "/sys/devices",
        "/sys/devices/virtual", "/sys/kernel", "/sys/kernel/debug", "/sys/kernel/tracing", "/sys/class/thermal", "/sys/class/input", "/sys/class/misc", "/sys/class/leds"};
    for (unsigned i = 0; i < sizeof more / sizeof *more; i++) mkdir(more[i], 0755);
    for (unsigned i = 0; i < sizeof links / sizeof *links; i++) if (lstat(links[i][1], &st)) symlink(links[i][0], links[i][1]);
    static const char *const mounts[] = {"/mnt/user/0/emulated", "/mnt/pass_through/0/emulated"};
    for (int i = 0; i < 2; i++) if (!lstat(mounts[i], &st) && S_ISLNK(st.st_mode)) { unlink(mounts[i]); mkdir(mounts[i], 0700); } // mounted in the last session, see linux_fuse.inc
    // Owners and modes as on a device.
    static const struct { const char *path; int mode, uid, gid; } modes[] = {{"/data", 0771, 1000, 1000}, {"/data/app", 0771, 1000, 1000}, {"/data/data", 0771, 1000, 1000}, {"/data/local", 0751, 0, 0}, {"/data/local/tmp", 0771, 2000, 2000}, {"/data/misc", 01771, 1000, 9998},
        {"/data/system", 0775, 1000, 1000}, {"/data/user", 0511, 1000, 1000}, {"/data/user_de", 0511, 1000, 1000}, {"/data/user_de/0", 0771, 1000, 1000}, {"/data/dalvik-cache", 0771, 0, 0}, {"/mnt", 0755, 0, 1000}, {"/mnt/user", 0750, 0, 1023}, {"/storage", 0710, 2000, 9997},
        {"/storage/emulated", 0550, 1023, 1023}, {"/storage/emulated/0", 02770, 1023, 1023}, {"/system/bin", 0751, 0, 2000}, {"/system/xbin", 0750, 0, 2000}, {"/vendor/bin", 0751, 0, 2000}, {"/product/bin", 0751, 0, 2000}, {"/system/build.prop", 0600, 0, 0}, {"/vendor/build.prop", 0600, 0, 0},
        {"/dev/socket", 0777, 0, 0}, {"/dev/cpuset", 0555, 1000, 1000}, {"/dev/cpuset/top-app", 0755, 1000, 1000}, {"/dev/cpuctl", 0555, 1000, 1000}, {"/dev/memcg", 0555, 0, 0}, {"/tmp", 0771, 2000, 2000}};
    for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++)
        if (!stat(modes[i].path, &st) && ((st.st_mode & 07777) != modes[i].mode || st.st_uid != modes[i].uid || st.st_gid != modes[i].gid)) { chown(modes[i].path, modes[i].uid, modes[i].gid); chmod(modes[i].path, modes[i].mode); }
    // At the first start nobody has listed the modules yet, and linkerconfig and servicemanager want to know them.
    if (access("/apex/apex-info-list.xml", R_OK)) system("/vendor/bin/x86dbt-apexd list");
    // Which libraries see which: made by Android's own tool, as at each start of a device.
    if (!access("/apex/com.android.runtime/bin/linkerconfig", X_OK)) {
        mkdir("/linkerconfig", 0755);
        system("/apex/com.android.runtime/bin/linkerconfig --target /linkerconfig 2>/dev/null");
    }
    static const char *const env[][2] = {{"ANDROID_BOOTLOGO", "1"}, {"ANDROID_ROOT", "/system"}, {"ANDROID_ASSETS", "/system/app"}, {"ANDROID_DATA", "/data"}, {"ANDROID_STORAGE", "/storage"},
        {"ANDROID_ART_ROOT", "/apex/com.android.art"}, {"ANDROID_I18N_ROOT", "/apex/com.android.i18n"}, {"ANDROID_TZDATA_ROOT", "/apex/com.android.tzdata"}, {"EXTERNAL_STORAGE", "/sdcard"},
        {"PATH", "/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/odm/bin:/vendor/bin:/vendor/xbin"}};
    for (unsigned i = 0; i < sizeof env / sizeof *env; i++) setenv(env[i][0], env[i][1], 1);
    setenv("ASEC_MOUNTPOINT", "/mnt/asec", 1);
    FILE *f = fopen("/init.environ.rc", "r");
    char line[512], key[128], val[256];
    while (f && fgets(line, sizeof line, f)) if (sscanf(line, " export %127s %255s", key, val) == 2) setenv(key, val, 1);
    if (f) fclose(f);
    system("rm -rf /sys/fs/bpf/*"); // of the last session
    mkdir("/sys/fs/bpf", 0755);
    chmod("/sys/fs/bpf", 01777);
    chmod("/apex/com.android.tethering/bin/for-system/clatd", 06755); // the archive has no such bits
    chmod("/apex/com.android.tethering/bin/for-system", 0750);
    class_paths();
    read_rc("/system/etc/init/hw/init.rc");
    read_rc("/system/etc/init/hw/init.zygote64.rc");
    read_dir("/system/etc/init");
    read_dir("/system_ext/etc/init");
    read_dir("/vendor/etc/init");
    DIR *d = opendir("/apex");
    struct dirent *e;
    while (d && (e = readdir(d))) { char p[300]; if (e->d_name[0] == '.') continue; snprintf(p, sizeof p, "/apex/%s/etc", e->d_name); read_dir(p); }
    if (__system_property_get("persist.sys.usb.config", val) && !strcmp(val, "adb")) { debugging(true); if (find("adbd")) start(find("adbd")); } // as init.usb.rc says
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "wait:", 5)) { // until a property has a value
            char v[PROP_VALUE_MAX];
            for (int k = 0; k < 1200 && !__system_property_get(argv[i] + 5, v); k++) usleep(50000);
            continue;
        }
        if (!strncmp(argv[i], "sh:", 3)) { // a command that runs beside the services, for debugging
            if (!fork()) { execl("/system/bin/sh", "sh", "-c", argv[i] + 3, NULL); _exit(127); }
            continue;
        }
        bool wait = !strncmp(argv[i], "exec:", 5); // until it has ended
        Service *s = find(argv[i] + (wait ? 5 : 0));
        if (wait && s) {
            int st = 0;
            start(s);
            waitpid(s->pid, &st, 0);
            say("[init] %s ended", s->name, 0); say("%s with status %#lx\n", "", st);
            s->pid = 0;
        } else if (s) start(s); else say("[init] there is no service %s\n", argv[i], 0);
    }
    // "Disable HW overlays", as in the developer options: the composer shows one buffer, so
    // SurfaceFlinger has to put all layers into it.
    if (find("surfaceflinger") && find("surfaceflinger")->pid && !fork()) {
        execl("/system/bin/sh", "sh", "-c", "while ! service check SurfaceFlinger | grep -q ': found'; do sleep 0.5; done; service call SurfaceFlinger 1008 i32 1", NULL);
        _exit(127);
    }
    for (bool booted = false;;) {
        char m[128], up[PROP_VALUE_MAX];
        if (!booted && __system_property_get("sys.boot_completed", up) && up[0] == '1') {
            booted = true;
            if (find("x86dbt-desktop")) start(find("x86dbt-desktop"));
            // There is no setup wizard, which would say so; until then neither the home key nor the settings work.
            // Apps stay in the background, as one expects on a desktop. (Until 12-24 only four of them did.)
            if (!fork()) {
                execl("/system/bin/sh", "sh", "-c", "for x in 'set ac 1' 'set status 2' 'set level 67' 'set present 1'; do cmd battery $x; done; " // there is none; `present` comes last, as Android shuts down when there is one that is empty
                      "settings put global stay_on_while_plugged_in 7; locksettings set-disabled true; input keyevent WAKEUP; "
                      "device_config delete activity_manager max_cached_processes; settings put global captive_portal_mode 0; [ \"$(settings get global x86dbt_volume)\" = 1 ] || { cmd media_session volume --stream 3 --set 15 >/dev/null; settings put global x86dbt_volume 1; }; settings put global device_provisioned 1; [ \"$(settings get global x86dbt_ime)\" = 1 ] || { ime enable x86dbt.ime/.Ime && ime set x86dbt.ime/.Ime && settings put global x86dbt_ime 1; }; [ \"$(settings get system status_bar_show_battery_percent)\" = null ] && settings put system status_bar_show_battery_percent 1; "
                      // Android has a list of games that get OpenGL ES through Vulkan, which is the processor here: they shall have the driver, too.
                      "[ \"$(settings get global angle_gl_driver_selection_pkgs)\" = null ] && { settings put global angle_gl_driver_selection_pkgs com.dreamgames.royalmatch,com.dts.freefiremax,com.dxx.firenow,com.gramgames.mergedragons,com.ludo.king,com.mojang.minecraftpe,com.my.defense,com.nintendo.zaka,com.os.airforce,com.playrix.fishdomdd.gplay,io.teslatech.callbreak,jp.konami.prospia,net.peakgames.toonblast; "
                      "settings put global angle_gl_driver_selection_values native,native,native,native,native,native,native,native,native,native,native,native,native; }; "
                      // An app for upright screens in a wide window: Android explains over it how to split the screen, which is not here.
                      "wm set-letterbox-style --isEducationEnabled false; "
                      "settings put secure user_setup_complete 1; settings put system screen_off_timeout 2147483647; "
                      "for p in com.google.android.healthconnect.controller com.google.android.federatedcompute com.google.android.ondevicepersonalization.services "
                      "com.google.android.rkpdapp com.google.android.cellbroadcastreceiver com.android.managedprovisioning com.android.dynsystem "
                      "com.android.providers.calendar com.android.devicelockcontroller; do pm disable-user --user 0 $p; done", NULL);
                _exit(127);
            }
        }
        long n = syscall(0x7749, m, sizeof m, 200); // the next "ctl." request: "start name"; or time to look around
        if (n > 0) {
            char *name = strchr(m, ' ');
            if (name) {
                *name++ = 0;
                Service *s = NULL;
                if (!strncmp(m, "interface_", 10)) {
                    for (s = services; s; s = s->next) for (int i = 0; i < s->faces; i++) if (!strcmp(s->face[i], name)) goto found;
                found:
                    if (!s || strcmp(m, "interface_start") || s->pid) continue;
                    say("[init] %s is wanted\n", name, 0);
                    start(s);
                    continue;
                }
                if (!strcmp(m, "powerctl")) power_off(name);
                if (!strcmp(m, "shutdown") || !strcmp(m, "reboot")) { // the button of the window
                    if (!fork()) { execl("/system/bin/svc", "svc", "power", m, NULL); _exit(127); }
                    continue;
                }
                if (!strcmp(m, "install")) { // from the window, see linux_desktop.inc; `name` is a number
                    say("[init] installs package %s\n", name, 0);
                    if (!fork()) {
                        setenv("n", name, 1);
                        execl("/system/bin/sh", "sh", "-c", "cd /data/local/tmp/install; "
                               // Android takes the libraries for x86_64 if there are any. Some apps have a few of those that came with a part of
                               // them, and the rest for arm64 only: they would not start.
                               "l=$(unzip -l $n.apk 'lib/*.so' 2>/dev/null); x=$(echo \"$l\" | grep -c ' lib/x86_64/'); a=$(echo \"$l\" | grep -c ' lib/arm64-v8a/'); "
                               "o=; [ $x -gt 0 ] && [ $((x * 2)) -lt $a ] && o='--abi arm64-v8a'; "
                               "r=$(pm install -r $o $n.apk 2>&1); echo \"$r\" > $n.tmp; mv $n.tmp $n.txt", NULL);
                        _exit(127);
                    }
                    continue;
                }
                s = find(name);
                if (!strcmp(name, "adbd")) { // the switch in the developer options, for which AdbService asks
                    debugging(!strcmp(m, "start"));
                    // It outlives a restart by a property, which Android's manager of USB devices sets. That one does not run without such devices.
                    if (!strcmp(m, "stop")) __system_property_set("persist.sys.usb.config", "none");
                    else if (!fork()) { execl("/system/bin/sh", "sh", "-c", "[ \"$(settings get global adb_enabled)\" = 1 ] && setprop persist.sys.usb.config adb", NULL); _exit(127); }
                }
                say("[init] ctl %s", m, 0); say(" %s\n", name, 0);
                if (s && !strcmp(m, "stop") && s->pid) { s->disabled = 1; kill(s->pid, SIGKILL); }
                else if (s && !strcmp(m, "start")) start(s);
            }
        }
        int st;
        for (pid_t k; (k = waitpid(-1, &st, WNOHANG)) > 0;) for (Service *s = services; s; s = s->next) if (s->pid == k) {
            say("[init] %s ended", s->name, 0); say("%s with status %#lx\n", "", st);
            s->pid = 0;
            state(s, "stopped");
            if (!strcmp(s->name, "bpfloader")) __system_property_set("bpf.progs_loaded", "1");
            if (!s->oneshot && !s->disabled && ++s->fails < 20) { if (now() - s->started < 5) usleep(500000); start(s); } // audioserver comes before its hardware service
        }
    }
}
