#!/system/bin/sh
# Allow root for KeyMagisk in Magisk's policy table (see ct07-keymagisk.rc).
[ -x /sbin/magisk ] || exit 0
U=$(stat -c %u /data/data/io.github.keymagisk 2>/dev/null) || exit 0
/sbin/magisk --sqlite "INSERT OR IGNORE INTO policies (uid,policy,until,logging,notification) VALUES($U,2,0,1,1)"
