#!/usr/bin/env python3
"""Let the stock libmnl.so (sha256 71b3b84f...) destroy a mutex twice.

When GPS stops, libmnl calls pthread_mutex_destroy() on a mutex it already
destroyed. Android 6 bionic returned EBUSY; Android 11 bionic aborts (FORTIFY)
and takes mnld down. The import is renamed to pthread_mutex_destrox (same
length), which libshim_ct07_mutex provides.

usage: mnl_mutex.py in.so out.so   (in place is fine; a patched input is left alone)
"""
import hashlib, sys

SHA_IN = "71b3b84fd17045b1aa3122ce38e38873100e676133ee51d57890bb8d97b126bc"
OLD = b"\0pthread_mutex_destroy\0"
NEW = b"\0pthread_mutex_destrox\0"

src, dst = sys.argv[1], sys.argv[2]
data = bytearray(open(src, "rb").read())
if data.count(NEW) == 1 and data.count(OLD) == 0:
    if src != dst:
        open(dst, "wb").write(data)
    print("already patched:", dst)
    sys.exit(0)
sha = hashlib.sha256(data).hexdigest()
if sha != SHA_IN:
    sys.exit("mnl_mutex: unexpected input sha256 " + sha)
assert data.count(OLD) == 1, "import not found once"
pos = data.find(OLD)
data[pos:pos + len(NEW)] = NEW
open(dst, "wb").write(data)
print("patched:", dst, hashlib.sha256(data).hexdigest())
