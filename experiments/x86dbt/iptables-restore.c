// Stands in for iptables-restore, which netd keeps running and feeds with rules. There is no
// firewall to change. After each batch netd sends a comment line and waits to see it again.
#include <stdio.h>
#include <string.h>

int main(void) {
    static char line[65536];
    setvbuf(stdin, NULL, _IONBF, 0);
    while (fgets(line, sizeof line, stdin)) if (line[0] == '#') { fputs(line, stdout); fflush(stdout); }
    return 0;
}
