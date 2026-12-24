// What init does for the zygote, and a client that asks it for a process. Static x86_64 Android.
//   zygote-init <class path file> [zygote arguments]   prepares sockets and environment, then becomes the zygote
//   zygote-init ask <args...>                          sends one request to /dev/socket/zygote, prints the pid
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

// Makes the directories that init.rc lists as "mkdir <path> <mode> [owner group]".
static void directories(const char *rc) {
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

static struct sockaddr_un addr(const char *name) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "/dev/socket/%s", name);
    return a;
}
static void service_socket(const char *name) {
    struct sockaddr_un a = addr(name);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    unlink(a.sun_path);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a)) { perror(name); exit(1); }
    char key[64], val[16];
    snprintf(key, sizeof key, "ANDROID_SOCKET_%s", name);
    snprintf(val, sizeof val, "%d", s);
    setenv(key, val, 1);
}
static int ask(int n, char **args) {
    struct sockaddr_un a = addr("zygote");
    int s = -1;
    setgid(1000);
    setuid(1000); // system: the only one it talks to
    for (int i = 0; i < 600; i++) { // it may still be starting
        s = socket(AF_UNIX, SOCK_STREAM, 0);
        if (!connect(s, (struct sockaddr *)&a, sizeof a)) break;
        close(s);
        s = -1;
        struct timespec t = {0, 100000000};
        nanosleep(&t, NULL);
    }
    if (s < 0) { perror("connect to the zygote"); return 1; }
    char m[8192];
    int len = snprintf(m, sizeof m, "%d\n", n);
    for (int i = 0; i < n; i++) len += snprintf(m + len, sizeof m - len, "%s\n", args[i]);
    if (write(s, m, len) != len) { perror("write"); return 1; }
    unsigned char r[5];
    int got = 0;
    for (int k; got < 5 && (k = read(s, r + got, 5 - got)) > 0;) got += k;
    if (got != 5) { printf("no answer from the zygote (%d bytes)\n", got); return 1; }
    int pid = r[0] << 24 | r[1] << 16 | r[2] << 8 | r[3];
    printf("zygote answered: pid %d, wrapper %d\n", pid, r[4]);
    return pid <= 0;
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "ask")) return ask(argc - 2, argv + 2);
    // Lines "export NAME value", as derive_classpath writes them.
    FILE *f = argc > 1 ? fopen(argv[1], "r") : NULL;
    if (!f) { fprintf(stderr, "zygote-init: no class path file\n"); return 1; }
    static char line[65536];
    while (fgets(line, sizeof line, f)) {
        char *name = line + 7, *val;
        line[strcspn(line, "\n")] = 0;
        if (strncmp(line, "export ", 7) || !(val = strchr(name, ' '))) continue;
        *val++ = 0;
        setenv(name, val, 1);
    }
    fclose(f);
    setenv("ANDROID_STORAGE", "/storage", 1);
    static const char *const roots[] = {"/mnt", "/storage", "/data", "/data_mirror", "/metadata", "/config", "/dev/socket", "/sys/fs", "/sys/fs/cgroup", "/sys/fs/cgroup/apps", "/sys/fs/cgroup/system"};
    for (unsigned i = 0; i < sizeof roots / sizeof *roots; i++) mkdir(roots[i], 0755);
    directories("/system/etc/init/hw/init.rc");
    mkdir("/data/user", 0711);
    mkdir("/data/user/0", 0771);
    // Services have no output but the log. The zygote checks its descriptors before each fork.
    int null = open("/dev/null", O_RDWR);
    for (int i = 0; i < 3; i++) dup2(null, i);
    if (null > 2) close(null);
    service_socket("zygote");
    service_socket("usap_pool_primary");
    // The boot image is compiled without read barriers, for the collector that needs userfaultfd.
    // It is chosen by this argument, and does without if the kernel has none.
    // Our own boot image (from odrefresh, see HANDOFF.md) is for the collector that ART takes by itself; the official
    // one is for CMC, which without userfaultfd now and then ruins the heap of a forked process.
    static char *std[] = {"zygote64", "-Xzygote", "/system/bin", "--zygote", "--socket-name=zygote", NULL, NULL};
    if (access("/data/misc/apexdata/com.android.art/dalvik-cache/x86_64/boot.art", R_OK)) {
        for (int i = 5; i > 2; i--) std[i] = std[i - 1];
        std[2] = "-Xgc:CMC";
    }
    char *args[32] = {0};
    int n = 0;
    for (; std[n]; n++) args[n] = std[n];
    for (int i = 2; i < argc && n < 31; i++) args[n++] = argv[i];
    execv("/system/bin/app_process64", args);
    perror("app_process64");
    return 1;
}
