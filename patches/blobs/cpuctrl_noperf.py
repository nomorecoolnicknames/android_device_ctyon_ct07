#!/usr/bin/env python3
"""Keep the stock libcam.utils.cpuctrl.so (sha256 487a1076...) from loading
libperfservicenative.

CpuCtrlImp::enable() calls into PerfService when the camera preview starts.
Android 11 has no MediaTek perf service, and the call comes back with the
object pointer gone (SIGSEGV at this+0x40). Without the library init() fails,
enable() sees no users and returns: the preview runs without the CPU boost.
The path is renamed to a file that does not exist, same length.

usage: cpuctrl_noperf.py in.so out.so   (in place is fine; a patched input is left alone)
"""
import hashlib, sys

SHA_IN = "487a10762e78449a9cb5b8ed398eac672e805f463a2e41c5159622654a3e180c"
OLD = b"/system/lib/libperfservicenative.so\0"
NEW = b"/system/lib/libperfservicenative.no\0"

src, dst = sys.argv[1], sys.argv[2]
data = bytearray(open(src, "rb").read())
if data.count(NEW) == 1 and data.count(OLD) == 0:
    if src != dst:
        open(dst, "wb").write(data)
    print("already patched:", dst)
    sys.exit(0)
sha = hashlib.sha256(data).hexdigest()
if sha != SHA_IN:
    sys.exit("cpuctrl_noperf: unexpected input sha256 " + sha)
assert data.count(OLD) == 1, "path not found once"
pos = data.find(OLD)
data[pos:pos + len(NEW)] = NEW
open(dst, "wb").write(data)
print("patched:", dst, hashlib.sha256(data).hexdigest())
