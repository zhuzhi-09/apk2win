#!/system/bin/sh
# What does Android look like from inside? Run it on a phone and on ours, then compare: compare.py
#   adb push probe.sh /data/local/tmp/ ; adb shell sh /data/local/tmp/probe.sh > phone.txt
# It only reads, and leaves out what identifies a person or a device (serial numbers, addresses, accounts).
s() { echo "=== $1"; }
quiet() { grep -viE 'serial|imei|meid|iccid|imsi|msisdn|macaddr|mac_addr|bt_addr|bdaddr|androidid|gsf|account|ssid|phone.?number|dhcp|dns|hostname|boot.?id|boothash|build.?date|\.date|fingerprint|vbmeta|salt'; }
s props; getprop | quiet | sort
s proc_self
for f in status stat statm limits cgroup oom_score_adj wchan attr/current mountinfo mounts io sched comm cmdline auxv environ personality timerslack_ns; do
  if [ -r /proc/self/$f ]; then echo "$f: readable, $(wc -c < /proc/self/$f 2>/dev/null) bytes"; else echo "$f: $([ -e /proc/self/$f ] && echo 'not readable' || echo missing)"; fi; done
s status; grep -vE '^(Pid|Tgid|PPid|Ngid|Vm|Rss|voluntary|nonvoluntary|Hugetlb)' /proc/self/status
s limits; cat /proc/self/limits
s maps_shape; awk '{n++; if ($4!="00:00") dev++; if ($5!="0") ino++; if ($3!="00000000") off++; if ($6 ~ /^\//) file++; if ($6 ~ /^\[/) named++} END {print "entries " (n>0), "with a device " (dev>0), "with an inode " (ino>0), "with an offset " (off>0), "files " (file>0), "named " (named>0)}' /proc/self/maps
awk '{print $2, $6}' /proc/self/maps | sed 's/[0-9a-f]\{6,\}/#/g' | sort -u
s proc_files
for f in cpuinfo meminfo version uptime loadavg stat vmstat filesystems devices misc modules cmdline mounts swaps zoneinfo pagetypeinfo diskstats interrupts bus/input/devices net/tcp net/tcp6 net/udp net/unix net/route net/dev net/arp sys/kernel/osrelease sys/kernel/random/boot_id sys/kernel/random/uuid sys/kernel/randomize_va_space sys/kernel/pid_max sys/vm/overcommit_memory sys/vm/max_map_count sys/fs/file-max tty/drivers asound/cards; do
  if r=$(head -c 65536 /proc/$f 2>&1); then echo "$f: $(echo "$r" | wc -l | sed 's/[2-9][0-9]*\|1[0-9][0-9]*/some/') lines"; else echo "$f: ${r##*: }"; fi; done
s cpuinfo; sed 's/[0-9.]\{4,\}/#/g' /proc/cpuinfo | sort -u
s meminfo_fields; cut -d: -f1 /proc/meminfo
s kernel; uname -srm; sed 's/[(#].*//' /proc/version
s sys
for f in /sys/class/power_supply /sys/class/thermal /sys/class/net /sys/class/input /sys/class/graphics /sys/class/android_usb /sys/class/leds /sys/class/kgsl /sys/class/misc /sys/block /sys/devices/system/cpu /sys/devices/soc0 /sys/fs/selinux /sys/fs/bpf /sys/kernel/debug /sys/module /sys/devices/virtual/dmi; do echo "$f: $(ls $f 2>&1 | wc -l | awk '{print ($1>0)?"there":"empty"}') $([ -e $f ] || echo missing)"; done
for f in /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq /sys/devices/system/cpu/possible /sys/devices/system/cpu/present /sys/class/power_supply/battery/capacity /sys/class/thermal/thermal_zone0/temp; do echo "$f: $(cat $f 2>&1 | head -1 | sed 's/.*: //')"; done
s dev; ls /dev | sed 's/[0-9][0-9]*/N/g' | sort -u
s root; ls -l / | awk 'NR>1 {print $1, $3, $4, $8, $9, $10}'
s selinux; getenforce; id -Z 2>&1
s binaries; for d in /system/bin /system/xbin /vendor/bin; do echo "$d: $(ls $d 2>/dev/null | wc -l)"; done; for b in su busybox magisk; do command -v $b || echo "no $b"; done
s services; service list | awk '{print $2}' | tr -d : | sort
s hals; lshal -i 2>/dev/null | grep '@' | awk '{print $1}' | sort
s features; pm list features | sort
s libraries; pm list libraries | sort
s sensors; dumpsys sensorservice 2>/dev/null | grep -c 'type:'
s audio; dumpsys media.audio_flinger 2>/dev/null | grep -E 'Output thread|Sample rate' | sed 's/0x[0-9a-f]*/#/g' | sort -u | head -8
s codecs; dumpsys media.player 2>/dev/null | grep -oE '"(video|audio)/[^"]*"' | sort -u
s display; wm size; wm density; dumpsys SurfaceFlinger 2>/dev/null | grep -m2 -E 'GLES|EGL version' | cut -c1-120
s network; dumpsys connectivity 2>/dev/null | grep -cE 'NetworkAgentInfo'; dumpsys wifi 2>/dev/null | grep -m1 'Wi-Fi is'
s webview; dumpsys webviewupdate 2>/dev/null | grep 'Current WebView'
s settings; for k in adb_enabled development_settings_enabled airplane_mode_on; do echo "$k $(settings get global $k)"; done
s end
