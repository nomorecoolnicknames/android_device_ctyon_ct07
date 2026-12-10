#!/usr/bin/env python3
"""Patch libGLES_mali.so (CT07 / MT6737 Mali-T720 r?, sha256 6186b42b...) so that
its program-binary compressor works with zlib >= 1.2.9.

The driver calls deflateInit_() on a z_stream on the stack and then copies
the 56-byte z_stream into a heap object. zlib 1.2.9+ checks state->strm ==
strm, so deflate() and deflateEnd() on the copy fail with Z_STREAM_ERROR:
nothing is ever compressed (the EGL blob cache gets nothing) and the
deflate state (~256 KB: window, prev, head, pending) leaks on every call.
The patch rewrites the copy (same 11 instructions, same registers on exit)
and points state->strm at the copy.

usage: mali_zfix.py in.so out.so   (in place is fine; a patched input is left alone)
"""
import hashlib, struct, sys

SHA_IN = "6186b42b699f73eeee910b50f4f1426c9737593b0d43f804daa15d1387bf8ea1"
SHA_OUT = "a0de2ac2a4fe49e1d4072743b45fffea06e32bbde38c4d1a33ceac949c0ba8b1"
OFF = 0x43a0dc - 0x98000          # vaddr -> file offset of the text segment
OLD = [0xe1a0e00d, 0xe1a0c005, 0xe285403c, 0xe8be000f, 0xe8ac000f, 0xe8be000f,
       0xe8ac000f, 0xe8be000f, 0xe8ac000f, 0xe89e0003, 0xe88c0003]
NEW = [0xe89d501f,  # ldm  sp, {r0-r4, ip, lr}     z_stream words 0-6
       0xe885501f,  # stm  r5, {r0-r4, ip, lr}
       0xe28de01c,  # add  lr, sp, #28
       0xe89e101f,  # ldm  lr, {r0-r4, ip}          words 7-12 (r0 = state)
       0xe285e01c,  # add  lr, r5, #28
       0xe88e101f,  # stm  lr, {r0-r4, ip}
       0xe5805000,  # str  r5, [r0]                 state->strm = copy
       0xe59d1034,  # ldr  r1, [sp, #52]            word 13
       0xe5851034,  # str  r1, [r5, #52]
       0xe285403c,  # add  r4, r5, #60              (as before: next_out)
       0xe1a00000]  # nop

src, dst = sys.argv[1], sys.argv[2]
data = bytearray(open(src, "rb").read())
sha = hashlib.sha256(data).hexdigest()
if sha == SHA_OUT:
    if src != dst:
        open(dst, "wb").write(data)
    print("already patched:", dst)
    sys.exit(0)
if sha != SHA_IN:
    sys.exit("unexpected input sha256 " + sha)
cur = list(struct.unpack_from("<11I", data, OFF))
if cur != OLD:
    sys.exit("unexpected code at 0x%x" % OFF)
struct.pack_into("<11I", data, OFF, *NEW)
if hashlib.sha256(data).hexdigest() != SHA_OUT:
    sys.exit("patched result has an unexpected sha256")
open(dst, "wb").write(data)
print("patched:", dst)
