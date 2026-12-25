#!/bin/bash
# What a shell needs from the system: processes, signals, pipes, files. Run by regress.ps1.
fails=0
t() { local n="$1" want="$2"; shift 2; local got; got=$("$@" 2>&1); if [ "$got" = "$want" ]; then echo "[PASS] $n"; else echo "[FAIL] $n: got <$got> want <$want>"; fails=$((fails + 1)); fi; }
cd /tmp; rm -rf w; mkdir w; cd w
t pipeline 5050 bash -c 'seq 100 | awk "{s+=\$1} END {print s}"'
t "sort | uniq" "3 a" bash -c 'printf "a\nb\na\na\n" | sort | uniq -c | sort -rn | head -1 | sed "s/^ *//"'
t heredoc "x 1" bash -c $'cat <<X\nx $((0+1))\nX'
t "exit status" 7 bash -c '(exit 7); echo $?'
t "killed status" 143 bash -c 'sleep 9 & kill $!; wait $!; echo $?'
t "trap in shell" "got usr1" bash -c 'trap "echo got usr1" USR1; kill -USR1 $$; :'
t "trap from child" "chld ok" bash -c 'trap "echo chld ok; exit" USR1; (sleep 0.2; kill -USR1 $$) & while :; do :; done'
t "trap wakes wait" "woke" bash -c 'trap "echo woke; exit" USR1; (sleep 0.2; kill -USR1 $$) & sleep 5 >/dev/null 2>&1 & wait'
t "symlink" "data" bash -c 'echo data > f; ln -s f l; cat l'
t readlink f readlink l
t "ls -l link" "l -> f" bash -c 'ls -l l | sed "s/.* l /l /"'
t rename "data" bash -c 'mv f g; ln -sf g l; cat l'
t "unlink" "gone" bash -c 'rm l g; ls | wc -l | grep -q "^0" && echo gone'
t "mkdir -p, find" "./a/b/c" bash -c 'mkdir -p a/b/c; find . -name c'
t "rm -r" "" rm -r a
t append "1
2" bash -c 'echo 1 > x; echo 2 >> x; cat x'
t "named pipe" "p 1 2 3 end" bash -c 'mkfifo -m 640 np; (echo 1; sleep 0.1; echo 2 3) > np & x=$(cat np); echo $(stat -c %A np | cut -c1) $x end; rm np'
t "named pipe, open both ways" "one two" bash -c 'mkfifo np; exec 7<>np; echo one >&7; read a <&7; (sleep 0.1; echo two > np) & read -t 3 b <&7; echo $a $b; rm np'
t "named pipe, no reader" "refused" perl -MFcntl -MPOSIX -e 'mkfifo("np", 0600); print sysopen(F, "np", O_WRONLY | O_NONBLOCK) ? "open" : $! == ENXIO ? "refused" : "$!"; unlink "np"'
t "multicast" "one two" perl -MSocket -e 'socket(S,AF_INET,SOCK_DGRAM,0); bind(S,sockaddr_in(45454,INADDR_ANY)); setsockopt(S,0,35,inet_aton("224.0.0.199").inet_aton("0.0.0.0")) or die $!; setsockopt(S,0,42,pack("Lx4SnA4x120",2,2,0,inet_aton("224.0.0.198"))) or die $!; for(["199","one"],["198","two"]) { send(S,$$_[1],0,sockaddr_in(45454,inet_aton("224.0.0.$$_[0]"))) or die $!; $r=""; vec($r,fileno(S),1)=1; select($r,undef,undef,5) or die "nothing"; recv(S,$b,99,0); push @g,$b } print "@g"'
t "colon name" "a:b" bash -c 'touch a:b; ls a*; rm a:b'
t "perl" "perl 4950" perl -e 'my $s=0; $s+=$_ for 0..99; print "perl $s"'
t "perl fork" "child 3" perl -e 'my $p=fork; if(!$p){exit 3} waitpid($p,0); print "child ".($?>>8)'
t "perl regexp file" "root" perl -ne 'print $1 if /^(root):/' /etc/passwd
t "tar gz" "hello" bash -c 'mkdir d; echo hello > d/f; tar czf d.tgz d; rm -r d; tar xzf d.tgz; cat d/f'
t "sha256" "5891b5b522d5df086d0ff0b110fbd9d21bb4fc7163af34d08286a2e846f6be03" bash -c 'echo hello | sha256sum | cut -d" " -f1'
t "subshell cwd" "/tmp/w" bash -c '(cd /; true); pwd'
t "redirect stderr" "err" bash -c 'ls /nope 2>e; test -s e && echo err'
t "fd 3" "three" bash -c 'exec 3>f3; echo three >&3; exec 3>&-; cat f3'
t "process subst" "same" bash -c 'diff <(echo a) <(echo a) && echo same'
t "timeout" 124 bash -c 'timeout 0.3 sleep 5; echo $?'
t "sigpipe" "1" bash -c 'yes | head -1 | wc -l'
t "dash" "dash 3" dash -c 'echo dash $((1+2))'
t "script shebang" "sh ran a b" bash -c 'printf "#!/bin/sh\necho sh ran \$@\n" > s; chmod +x s; ./s a b'
t "env" "v" env X=v bash -c 'echo $X'
t "xargs" "1 2
3" bash -c 'seq 3 | xargs -n2 echo'
t "dpkg" "bash" dpkg-query -W -f '${Package}' bash
t "big pipe" 10000000 bash -c 'head -c 10000000 /dev/zero | cat | wc -c'
t "date" "2000-01-01" date -u -d @946684800 +%F
t "touch -d" "946684800" bash -c 'touch -d @946684800 tt; stat -c %Y tt'
t "bg jobs" "a
b" bash -c '(sleep 0.1; echo a) & (sleep 0.4; echo b) & wait' 
t "utf-8 name" "中文" bash -c 'touch 中文; ls 中*'
t "exec keeps pid" "same" bash -c 'a=$(sh -c "echo \$\$; exec sh -c \"echo \\\$\\\$\""); set -- $a; [ $1 = $2 ] && echo same'
t "random differs" 2 bash -c '(head -c 8 /dev/urandom | od -An -tx8; head -c 8 /dev/urandom | od -An -tx8) | sort -u | wc -l'
t ".. after a link" "ok" bash -c 'mkdir -p real/sub; echo ok > real/x; ln -s real/sub lnk; cat lnk/../x'
t "signals and pipe writes" "3000000" perl -e 'use POSIX; pipe(R,W); if(!fork){close W; my $n=0; while(my $k=sysread(R,my $b,3000)){$n+=$k; select(undef,undef,undef,0.001) if $n%60000==0} print $n; exit} close R; $SIG{ALRM}=sub{}; my $on=pack("q4",0,20000,0,20000); my $off=pack("q4",0,0,0,0); syscall(38,0,$on,0); my $d="x"x300000; for(1..10){my $o=0; while($o<300000){my $k=syswrite(W,$d,300000-$o,$o); $o+=$k if defined $k}} close W; syscall(38,0,$off,0); wait'
t "nonblocking pipe" "65536 EAGAIN" perl -e 'use Fcntl; use Errno; pipe(R,W); fcntl(W,F_SETFL,O_NONBLOCK|O_WRONLY); my $k=syswrite(W,"x"x100000); my $j=syswrite(W,"y"x10); print $k," ",(!defined $j && $!{EAGAIN})?"EAGAIN":"no"'
t "ignored children" "-1" perl -e '$SIG{CHLD}="IGNORE"; for(1..5){fork or exit} print wait'
t "stop and continue" "Stopped 0" bash -c 'exec 3>&1 >/dev/null 2>&1; set -m; sleep 0.6 & kill -STOP $!; sleep 0.2; set -- $(jobs); kill -CONT %1; wait %1; echo $2 $? >&3'
t "deep recursion" "ok" bash -c 'f(){ [ $1 -gt 0 ] && f $(($1-1)); return 0; }; f 1500; echo ok'
t "many arguments" "50000" bash -c 'set -- $(/bin/echo $(seq 1 50000)); echo $#'
t "file mode" "640" bash -c 'touch m; chmod 640 m; stat -c %a m'
t "hard link" "2 same" bash -c 'echo a > h1; ln h1 h2; [ h1 -ef h2 ] && echo $(stat -c %h h1) same'
t "flock" "busy" bash -c '(flock 9; sleep 0.5) 9>lk & sleep 0.2; flock -n lk true || echo busy; wait'
t "links made at once" "20" bash -c 'mkdir L; for i in $(seq 20); do ln -s t$i L/l$i & done; wait; ls L | wc -l'
t "names that differ in case" "low UP" bash -c 'mkdir C; cd C; echo low > cc; echo UP > CC; echo $(cat cc CC)'
t "odd names" "3" bash -c 'mkdir O; cd O; touch "a?b" "c*d" "e|f"; ls | wc -l'
t "ps" "1" bash -c 'ps -e | grep -c " ps$"'
t "large read" "20000000" bash -c 'head -c 20000000 /dev/zero > z; dd if=z bs=32M 2>/dev/null | wc -c'
t "waiting costs no CPU" "idle" bash -c 'TIMEFORMAT="%U %S"; x=$( { time (sleep 1 & sleep 1 & sleep 1 & wait); } 2>&1 ); set -- ${x//./}; [ $((10#$1 + 10#$2)) -lt 700 ] && echo idle || echo "busy $x"'
t "no x, no exec" "126" bash -c 'echo "echo hi" > nx; chmod 644 nx; ./nx 2>/dev/null; echo $?'
t "deep path" "deep" bash -c 'd=$(printf "directory-%s/" $(seq 60)); mkdir -p $d; echo deep > $d/f; cat $d/f; rm -r directory-1'
t "useradd" "tu:/home/tu" bash -c 'groupadd tg && useradd -g tg -d /home/tu tu; getent passwd tu | cut -d: -f1,6; userdel tu; groupdel tg 2>/dev/null; :'
# dpkg: install, upgrade with a changed conffile, verify, purge
cat > mkdeb <<'X'
# mkdeb version: a package with a bit of everything
rm -rf p; mkdir -p p/DEBIAN p/etc p/usr/bin p/usr/share/tpkg/Sub
printf 'Package: tpkg\nVersion: %s\nArchitecture: all\nMaintainer: a <a@b.c>\nDescription: test\n' $1 > p/DEBIAN/control
echo conf$1 > p/etc/tpkg.conf; echo /etc/tpkg.conf > p/DEBIAN/conffiles
printf '#!/bin/sh\necho tool%s\n' $1 > p/usr/bin/tpkg-a; chmod 755 p/usr/bin/tpkg-a; ln p/usr/bin/tpkg-a p/usr/bin/tpkg-b; ln -s tpkg-a p/usr/bin/tpkg-c
echo 1 > p/usr/share/tpkg/A::B.3pm; echo 2 > p/usr/share/tpkg/sub; echo mine > p/usr/share/divme
seq 60000 > p/usr/share/tpkg/big
cat > p/DEBIAN/preinst <<'Y'
#!/bin/sh
set -e
[ "$1" != install ] || dpkg-divert --quiet --package tpkg --add --rename --divert /usr/share/divme.orig /usr/share/divme
Y
cat > p/DEBIAN/postinst <<'Y'
#!/bin/sh
set -e
update-alternatives --quiet --install /usr/bin/tpkg tpkg /usr/bin/tpkg-c 10
Y
cat > p/DEBIAN/prerm <<'Y'
#!/bin/sh
set -e
[ "$1" != remove ] || update-alternatives --quiet --remove tpkg /usr/bin/tpkg-c
Y
cat > p/DEBIAN/postrm <<'Y'
#!/bin/sh
set -e
[ "$1" != remove ] || dpkg-divert --quiet --package tpkg --remove --rename --divert /usr/share/divme.orig /usr/share/divme
Y
chmod 755 p/DEBIAN/*inst p/DEBIAN/*rm
dpkg-deb --root-owner-group -b p tpkg$1.deb > /dev/null
X
export DEBIAN_FRONTEND=noninteractive
echo orig > /usr/share/divme
t "dpkg -i" "tool1 mine orig 2" bash -c 'bash mkdeb 1 && dpkg -i tpkg1.deb >/dev/null && echo $(tpkg; cat /usr/share/divme /usr/share/divme.orig; stat -c %h /usr/bin/tpkg-b)'
t "dpkg upgrade" "tool2 mine too" bash -c 'echo mine too > /etc/tpkg.conf; bash mkdeb 2 && dpkg --force-confold -i tpkg2.deb >/dev/null 2>&1 && echo $(tpkg-b; cat /etc/tpkg.conf)'
t "dpkg -V, --audit" "??5?????? c /etc/tpkg.conf" bash -c 'dpkg -V tpkg; dpkg --audit tpkg'
t "dpkg -P" "orig" bash -c 'dpkg -P tpkg >/dev/null; ls -d /usr/bin/tpkg* /etc/tpkg* /usr/share/tpkg /usr/share/divme.orig 2>/dev/null; cat /usr/share/divme'
rm -f /usr/share/divme
t "top sees a busy process" "busy" bash -c 'perl -e "1 while 1" & p=$!; x=$(top -bn2 -d0.5 | grep "^%Cpu" | tail -1); y=$(ps -o pcpu= -p $p); kill $p; echo "$x" | grep -q "100.0 id" || [ ${y%.*} -lt 50 ] || echo busy'
t "process and CPU directories" "same same 3" bash -c 'a=$(ls -d /sys/devices/system/cpu/cpu[0-9]* | wc -l); [ $a = $(nproc) ] && x=same; [ "$(ls /proc/$$/task)" = $$ ] && y=same; echo $x $y $(ls /proc/self/fd | grep -c "^[012]$")'
cd /; rm -rf /tmp/w
[ $fails = 0 ] && echo "ALL UBUNTU TESTS PASSED"
