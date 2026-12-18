#!/usr/bin/env python3
"""Rename the Thread::run import of a stock camera library to Thread::rux,
which only libshim_ct07_thread defines.

The camera blobs call Thread::run(NULL, ...) (PreviewClient::init() in
libcam.client, ThermalMonitorImp in libcam.camadapter, ...); Android 11
libutils aborts on a null name. A shim exporting Thread::run itself loses to libutils in the camera
HAL's lookup order, so the import gets a name only the shim has. The string is
the same length; undefined symbols are not in the hash tables.

usage: thread_rux.py in.so out.so   (in place is fine; a patched input is left alone)
"""
import hashlib, struct, sys

import os

# stock sha256 by file name
SHA_IN = {
    "libcam.client.so": "1de3c8600bfc1e9fc20d3aca5dde6dce8d52c339de326e4e8f7bc88b8dce6bd4",
    "libcam.camadapter.so": "88b1364ccbd0525542fe42983b385320781321953ac035cb59163a27da290212",
    "libcam.camnode.so": "4df14262170ff1786591d1653ff4be8909ee85e2e2e49807ecd70863da6feb4d",
    "libcam.sdkclient.so": "9ff0ba6723d47cc29231dc60f2bf313cc8fc75186f819190a5870cd9d76a85e3",
    "libcam.utils.sensorlistener.so": "cc370133fb60e99d438c72d3d3ef7b49c658923ddec63b1fc7f3b45442ac0b0f",
    "libcam3_app.so": "3e897ab1dd248283dfdf451a8398e8cbe33cb081052c27f46c3ab75abe6aa1cd",
    "libcam3_hwnode.so": "7d632b9311c78ccbf77c0657aaa48aa33d70f7e3ce06677c12ac80686d137d37",
    "libcam3_hwpipeline.so": "dedd8ebe35c639240c07604b93563629331ca64cd77ce20c95cab49f52ff4d25",
    "libcam3_utils.so": "c245c577c2805f2d1bcc27e5853331ad700ffbbbc9c653455b89354370fcc616",
}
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
if sha != SHA_IN.get(os.path.basename(src)):
    sys.exit("thread_rux: unexpected input sha256 %s for %s" % (sha, src))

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
