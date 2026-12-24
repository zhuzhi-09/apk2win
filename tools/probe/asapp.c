// asapp <uid> <program> ...: runs a program with the user, groups and SELinux label that Android gives to an app. For comparing with a phone.
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int n, char **v) {
    if (n < 3) return 2;
    int uid = atoi(v[1]);
    gid_t g[] = {3003, 9997, (gid_t)uid + 10000, (gid_t)uid + 40000};
    if (setgroups(4, g) || setresgid(uid, uid, uid) || setresuid(uid, uid, uid)) { perror("asapp"); return 1; }
    int f = open("/proc/self/attr/current", O_WRONLY);
    const char l[] = "u:r:untrusted_app_27:s0:c182,c256,c512,c768";
    if (f < 0 || write(f, l, sizeof l) < 0) perror("label");
    close(f);
    execvp(v[2], v + 2);
    perror(v[2]);
    return 127;
}
