# CCCI file system proxy protocol

This is the wire format the MD1 modem uses to ask the application processor for
files. It was recovered from the vendor driver
(`drivers/misc/mediatek/eccci/port_char.c`, `ccci_bm.h`, `port_cfg.c`), from the
*dual* CCCI file-system driver (`drivers/misc/mediatek/dual_ccci/ccci_fs_main.c`,
`include/ccci_fs.h`) and from the closed daemon `/system/bin/ccci_fsd`
(`md_fsd Ver:v2.02`) by disassembly, and every rule marked *measured* below was
confirmed by running that daemon and this one on the same request frames
(`tests/ccci_fsd/`, whose log is committed).

Everything below is the payload of the CCCI logical channel pair `CCCI_FS_RX`
(14) / `CCCI_FS_TX` (15), carried on CLDMA queue 1.

## 0. Two transports, one payload

The vendor daemon speaks whichever of two kernel interfaces
`/sys/kernel/ccci/version` selects (`FUN_00005d48` reads the node and returns 1
when it is absent):

| version | interface | daemon behaviour |
|---|---|---|
| 1, 2 | **dual_ccci** `ccci_fs`: `mmap()` 81940 bytes of `/dev/ccci_fs` (5 buffers of `{ u32 fs_ops; u8 buf[16384]; }`), `ioctl(0x4b01)` returns the index of a pending request, `ioctl(0x80044b02)` sends `{ length, index }` | request payload sits at `buffer[index] + 4`, replies are written there and announced with SEND |
| 3, 4, 5 | **ECCCI** `port_char.c`: one frame per `read()`/`write()` on `/dev/ccci_fs`, no `mmap`, no `'K'` ioctl | normal read/write |

This kernel has the `ccci_util` sysfs group (`ccci_util_lib_sys.c:618`) and
`version` returns `"3\n"` (`:150-161`), which selects the ECCCI transport. The
`v1` case in `tests/ccci_fsd/run.py` removes the node as a counterfactual to
show the blob's fallback: `mmap()` of the non-mappable char device returns an
unchecked error pointer and the blob dies before answering a request. Our daemon implements the
ECCCI transport only, because that is the one this kernel has.

The payload is the same in both: in the dual variant the 16 bytes described in
§1 are part of the buffer content, and the driver synthesises the
`struct ccci_header` fields from the message it sends.

## 1. Frame layout

Each `read()` from `/dev/ccci_fs` returns one *frame*:

```
struct fs_frame {
    __le32 hdr0;      /* +0    echo of the request header, bit 31 = "more" */
    __le32 length;    /* +4    total frame length in bytes, 20 + body      */
    __le32 hdr8;      /* +8    request header word, echoed + 1 in a reply  */
    __le32 index;     /* +12   buffer slot 0..4, echoed                    */
    __le32 op;        /* +16   operation code, 0x1001..0x1022              */
    __le32 count;     /* +20   number of segments that follow              */
    /* +24: count segments, each { __le32 len; u8 data[len] padded to 4 }   */
};
```

A frame is at most **3472 bytes** (the vendor port refuses larger writes), so
the body (`count` plus all segment bytes, padding included) is at most
**3452 bytes**. A message whose body is longer is split over several frames:
every frame but the last has bit 31 of `hdr0` set, and all of them carry the
same `hdr8` (which is the slot the daemon reassembles in). The largest body the
vendor daemon accepts is 16432 bytes.

The reply repeats the request's four header words with three measured rules
(they differ from what round 1 of this document claimed):

* `hdr0` is echoed with bit 31 cleared;
* `length` is recomputed;
* **`hdr8` is echoed plus one** (a request with `hdr8` 0 answers 1, 2 answers
  3, both measured);
* `index` is echoed unchanged;
* **the op word is the request op OR `0xffff0000`** (0x1016 answers
  `0xffff1016`).

Segment padding is *not* part of a segment: the vendor daemon leaves whatever
was in its buffer there, so a comparison must ignore those bytes.

## 2. Segments

All arguments and results travel as segments: a little-endian `__le32` length
followed by that many bytes, padded to four. Integer arguments are a segment of
length 4 holding the value — a bare word is *not* accepted (feeding one to the
vendor daemon makes it read the length field as the value).

**Path strings are UTF-16LE**, terminated with a two-byte NUL whose length is
included in the segment length. Measured: an ASCII path makes the vendor daemon
answer `-ENODEV` and log every second byte of the name. Nothing above U+00FF is
accepted by our daemon, which refuses such a name instead of truncating it to
its low byte the way the vendor daemon does.

The **first segment of a reply is always a `__le32` result**, and the codes are
the vendor daemon's own, not `-errno`. Measured by feeding both daemons failing
requests:

| code | when |
|---|---|
| `0` | success |
| `-2` | operation not implemented (`0x1018`, move with flag 0, unknown op, get drive) |
| `-4` | get-cluster-size: answered for every path, existing or not |
| `-6` | find-next explained in §2 |
| `-9` | path or file does not exist |
| `-10` | handle not open, or not a file handle where a file is needed |
| `-12` | OTP operation with no `/dev/otp` |
| `-16` | path contains `..` |
| `-18` | operation refused: create/remove a directory that exists/ is not empty, write on a read-only handle |
| `-19` | drive letter not `Z:`, `X:` or `Y:` |
| `-1` | OTP 0x101d, and the "written" field of a failed write |

Handles are **1-based and reused**: the first open answers 1, the next 2, and
closing 1 frees the number for the next open.

The operations whose answers carry data put the code first and the data after
it:

| op | reply segments |
|---|---|
| 0x1001 open | `code` = handle |
| 0x1002 seek | new offset |
| 0x1003 read | `code`, bytes read, the data |
| 0x1004 write | `code`, bytes written (`-1` on failure) |
| 0x1005 close | `code` |
| 0x1009 get file size | `code`, size |
| 0x100a get folder size | bytes used below the directory |
| 0x100c move | `code`; only flag 1 moves, everything else is `-2` |
| 0x100d count | `0` for every directory measured, including a populated one |
| 0x100e get disk info | `code`, 84 bytes (layout unknown, §5) |
| 0x1010 get attributes | `0x10` for a directory, `0` for a file, `-9` if missing |
| 0x1011 open-out | `code` = handle, 8 zero bytes |
| 0x1012 find first | `1`, 52-byte record, empty segment |
| 0x1013 find next | `0` with a record, `-6` when the directory ends |
| 0x1014 find close | `code` |
| 0x1015, 0x1019, 0x101c | `0` |
| 0x1016 | `1` |
| 0x1017 | no segments at all |
| 0x101b get cluster size | `-4`, see above |

## 3. Path translation and where the files come from

The modem addresses files with DOS style paths. Observations from the modem
image (`strings fw/modem_1_lwg_n.img`):

```
Z:\NVRAM\NVD_DATA
Z:\NVRAM\NVD_CORE
Z:\NVRAM\NVD_IMEI
Z:\NVRAM\CALIBRAT
Z:\NVRAM\IMPORTNT
Z:\NVRAM\SWCHANGE
Z:\NVRAM\SWCHANGE.TXT
Z:\%s%02X%02X%02X%02X.log        (modem log file names)
W:\dsp_5_wl_n.bin                (DSP image on other chips)
```

The daemon maps drive letters to partitions. Measured (`tests/ccci_fsd`):

```
Z:\NVRAM\NVD_DATA   ->  /data/nvram/md/NVRAM/NVD_DATA     (writable)
X:\NVRAM\NVD_IMEI   ->  /protect_f/md/NVRAM/NVD_IMEI       (factory copy)
Y:\...              ->  /protect_s/md/...                  (second copy)
```

* the drive letter is upper case and must be one of those three: `z:` and `C:`
  both answer `-19`;
* backslashes become slashes and the name is used **as sent** — there is no
  case folding (a name that only exists in lower case is not found);
* there is **no fallback** from one partition to another: `Z:\x` is answered
  from `/data/nvram/md/x` or not at all;
* a path with `..` answers `-16`, the vendor daemon's
  `Error, can't use relative path for security`;
* the daemon creates `/data/nvram`, `/data/nvram/md_cmn` and its own partition
  root at start-up (`mkdir 0770`) and nothing else.

On top of the vendor behaviour our daemon refuses any **symbolic link** below
the partition root (`-18`), because the vendor daemon follows them: a link
planted in nvdata makes it serve any file on the phone. Case `safety` in the
harness measures both.

### Copying the NVRAM off the phone

The modem data lives in three partitions on the CT07 (MT6737T, the same layout
as other MT6735 family devices):

| partition | Android mount | content |
|---|---|---|
| `nvdata` | `/data/nvram` | writable MD NVRAM, `md/NVRAM/*` |
| `protect_f` | `/protect_f` | read-only factory copy, `md/NVRAM/*` |
| `protect_s` | `/protect_s` | second factory copy on some units |

`/data/nvram/md/NVRAM` holds the `NVD_DATA`, `NVD_CORE`, `NVD_IMEI`,
`CALIBRAT`, `IMPORTNT` and `SWCHANGE*` files the modem asks for, and
`/data/nvram/md_cmn` the common (IMEI/model) part. Note that `NVD_DATA` alone
is typically 1-4 MB and contains the RF calibration of this individual phone;
`CALIBRAT` and `NVD_IMEI` are what makes it register and identify itself, so
copy them before flashing anything.

From a running Android with `adb root`:

```
adb root
adb pull /data/nvram/md      nvram-writable
adb pull /protect_f/md       nvram-factory
```

From TWRP (no Android running, works on a locked-but-unlocked device too):

```
adb shell dd if=/dev/block/by-name/nvdata   of=/tmp/nvdata.img
adb shell dd if=/dev/block/by-name/protect_f of=/tmp/protect_f.img
adb pull /tmp/nvdata.img . && adb pull /tmp/protect_f.img .
mkdir -p nvram-writable nvram-factory
sudo mount -o loop,ro nvdata.img   nvram-writable
sudo mount -o loop,ro protect_f.img nvram-factory
```

Then, on the device that runs mainline:

```
mkdir -p /var/lib/ct07-nvram /var/lib/ct07-nvram-ro
cp -a nvram-writable/md/.  /var/lib/ct07-nvram/
cp -a nvram-factory/md/.   /var/lib/ct07-nvram-ro/
chmod -R u+w /var/lib/ct07-nvram
```

`nvram-writable/md/.` is the thing that becomes drive `Z:`, i.e. after the copy
`/var/lib/ct07-nvram/NVRAM/NVD_DATA` must exist. Copying the directory
*contents* (`/.`) rather than the directory itself matters.

Because the modem writes into `NVD_DATA` on every registration, keep a pristine
copy: when a mainline experiment corrupts the NVRAM, restore it from
`/var/lib/ct07-nvram-ro` (or from a tarball) instead of from the phone.

## 4. Open modes — three bits, decoded and measured

The mode word is translated by the blob's ARM open handler (`0x9d20..0x9d48`):

```
mode 0             -> open(path, O_RDWR)
bit 0x10000        -> O_RDWR | O_CREAT
bit 0x20000        -> O_RDWR | O_CREAT | O_TRUNC (overrides 0x10000)
bit 0x10000000     -> add O_NONBLOCK
other non-zero     -> O_RDONLY (plus O_NONBLOCK if that bit)
```

The create mode argument is `0660` (`0x1b0`); `O_CLOEXEC` is not added. The
tests cover the full matrix `0..9, 16, 32, 0x10000..0x30000, 0x10000000,
0x10010000, 0x20010000` on existing and missing names against the stock
daemon, compare replies and the final tree byte for byte, and check the modes
without a create bit leave a 16-byte file intact. Error mapping uses the
blob's errno table: `ENOENT -> -9`, `EACCES -> -16`, `EMFILE -> -5`, every
other errno `-> -18`.

## 5. Blobs whose layout is only partly known

Two replies carry binary blobs. Their sizes are exact, their field layout is
not, and the differential harness compares everything except the bytes named
here (`declared_mask()` in `run.py`):

* **find record, 52 bytes** (ops 0x1012/0x1013): offsets 0..11 zero, two
  identical 8-byte blocks at 12 and 20 that change when the file's timestamp
  changes, the file's size at 28, the rest zero. The encoding of the two time
  blocks is *not* decoded: our daemon writes a DOS date/time there and the
  harness masks bytes 12..27. When a directory is exhausted the vendor daemon
  answers `-6` and repeats whatever was in its buffer, so that record is masked
  as well.
* **disk info, 84 bytes** (op 0x100e): the vendor daemon builds it from
  `statfs()`; its field order is unknown, so the harness compares only the
  length and the return code, and our daemon fills the fields it needs.
* **OTP length query** (0x101f) answers a 4-byte word from uninitialised
  memory; masked.

What would settle them: a phone, or a qemu-system build with a gdbstub, to dump
the structures the vendor daemon builds.

## 6. What the modem asks for at boot

Unchanged from the previous revision (it comes from the modem image strings,
not from a daemon run): `Z:\NVRAM\NVD_DATA`, `CALIBRAT`, `NVD_IMEI`,
`NVD_CORE`, `IMPORTNT`, `SWCHANGE`, `SWCHANGE.TXT`.

## 7. Error handling worth knowing

* The modem retries an operation when the reply is missing, so a daemon that
  dies mid-request leaves it waiting.
* `-ENODEV` from `/dev/ccci_fs` means the link is not up yet (the modem is
  gated, booting or being reset). Both daemons retry instead of exiting.
* The daemon takes a wake lock (`"ccci_fsd"`) around every request.

## 8. Testing without a phone

`tests/ccci_fsd/run.py` runs the vendor daemon and ours on the same request
frames in the same fake world; `tests/HARNESS.md` explains the fixture and
`tests/ccci_fsd/last-run.log` is the committed result.
