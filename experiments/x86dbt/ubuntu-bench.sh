#!/bin/bash
# Times everyday commands (ms). Same script for the x86_64 Ubuntu under x86dbt and the arm64
# one under wkernel; run by ubuntu-bench.ps1. Each line: name, best of N runs.
d=/tmp/a2w-bench; rm -rf $d; mkdir -p $d; cd $d
seq 1 400000 | awk '{print ($1*7919)%1000003, "line", $1}' > data
b() { # name runs command
    local best=999999999 i t0 t1 dt
    for ((i = 0; i < $2; i++)); do
        t0=${EPOCHREALTIME/./}; eval "$3" > out 2>&1; t1=${EPOCHREALTIME/./}
        dt=$((t1 - t0)); ((dt < best)) && best=$dt
    done
    printf '%s\t%d.%d\n' "$1" $((best / 1000)) $((best % 1000 / 100))
}
b "bash loop, 300k steps" 3 'for ((i=0,s=0;i<300000;i++)); do ((s+=i)); done; echo $s'
b "perl loop, 3M steps" 3 'perl -e "my \$s=0; for my \$i (1..3000000) { \$s += \$i % 7 } print \$s"'
b "perl regex over 400k lines" 3 'perl -ne "\$n++ if /(\\d+)5 line .*7\$/; END { print \$n }" data'
b "sha256sum 64 MB" 3 'head -c 64000000 /dev/zero | sha256sum'
b "gzip 8 MB of text" 3 'gzip -c data'
b "sort 400k lines" 3 'LC_ALL=C sort --parallel=1 -n data'
b "awk over 400k lines" 3 'awk "{s+=\$1} END {print s}" data'
b "grep over 400k lines" 3 'grep -c "99.*line.*3$" data'
b "start 1 program" 10 '/bin/true'
b "20 programs in a row" 3 'for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do /bin/true; done'
b "20 forks" 3 'for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do (:); done'
b "find /usr" 3 'find /usr -type f | wc -l'
b "perl hello" 3 'perl -e "print 1"'
sha256sum < out | cut -c1-8 > /dev/null
cd /; rm -rf $d
