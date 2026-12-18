#!/usr/bin/env python3
"""Rename the Thread::run import of the stock libcam.client.so (sha256 1de3c860...)
to Thread::rux, which only libshim_ct07_thread defines.

PreviewClient::init() calls Thread::run(NULL, ...); Android 11 libutils aborts on a
null name. A shim exporting Thread::run itself loses to libutils in the camera
HAL's lookup order, so the import gets a name only the shim has. The string is
the same length; undefined symbols are not in the hash tables.

usage: camclient_rux.py in.so out.so   (in place is fine; a patched input is left alone)
"""
import hashlib, struct, sys

SHA_IN = "1de3c8600bfc1e9fc20d3aca5dde6dce8d52c339de326e4e8f7bc88b8dce6bd4"
OLD = b"_ZN7android6Thread3runEPKcij\0"
NEW = b"_ZN7android6Thread3ruxEPKcij\0"

src, dst = sys.argv[1], sys.argv[2]
data = bytearray(open(src, "rb").read())
sha = hashlib.sha256(data).hexdigest()
if data.count(NEW) == 1 and data.count(OLD) == 0:
    if src != dst:
        open(dst, "wb").write(data)
    print("already patched:", dst)
    sys.exit(0)
if sha != SHA_IN:
    sys.exit("camclient_rux: unexpected input sha256 " + sha)

# .dynstr bounds from the section headers
shoff, = struct.unpack_from("<I", data, 0x20)
shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2e)
def sh(i):
    return struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize)
names_off = sh(shstrndx)[4]
dynstr = None
for i in range(shnum):
    s = sh(i)
    end = data.index(b"\0", names_off + s[0])
    if data[names_off + s[0]:end] == b".dynstr":
        dynstr = (s[4], s[4] + s[5])
assert dynstr, "no .dynstr"
pos = data.find(OLD, *dynstr)
assert pos >= 0 and data.find(OLD, pos + 1, dynstr[1]) < 0, "Thread::run not found once in .dynstr"
assert pos == dynstr[0] or data[pos - 1] == 0, "string is a shared suffix"
data[pos:pos + len(NEW)] = NEW
open(dst, "wb").write(data)
print("patched:", dst, hashlib.sha256(data).hexdigest())
