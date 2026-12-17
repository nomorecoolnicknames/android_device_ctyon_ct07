/*
 * The MediaTek side of the Bluetooth HCI HAL for the CT07 (MT6737T, MT6625L,
 * CONSYS on the SOC).
 *
 * This is the part of android.hardware.bluetooth@1.0-service.mtk that knows
 * about the vendor firmware configuration.  It is written from
 * bt/SPEC-libbluetooth_mtk.md (the stock libbluetooth_mtk.so, function by
 * function) and started from the open HAL that ships in
 * $T/vendor/mediatek/hidl/bluetooth, with four deltas:
 *
 *   1. the chip id is read at run time from persist.mtk.wcn.combo.chipid,
 *      not compiled in (open radiomod.c:67 M2NOTE_BT_SOC_CHIP_ID);
 *   2. the BD address comes from the NVRAM record (libnvram, LID 1) and is
 *      handed to the controller unchanged, in HCI order;
 *   3. the command script is the stock blob's order (Reset after the
 *      parameters, no 0xFC72/0xFC22/0x1804), not the open port's;
 *   4. nothing here ever writes NVRAM.  There is no writer in this file, and
 *      the stock default table (which programs a placeholder address that
 *      encodes the chip id) is not used: if no usable address is stored, the
 *      configuration stops and reports it.
 *
 * Byte-level behaviour, with blob addresses, is in bt/SPEC-libbluetooth_mtk.md
 * §4-§7.  No phone was attached: this is compared against the blob on a host,
 * with tests/hci_diff.cc.
 */

#pragma once

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

namespace ct07bt {

/* ------------------------------------------------------------------ record */

/* ap_nvram_btradio_struct, 64 bytes: $T/.../CFG_BT_File.h:44-60.  The blob
 * proves the size (record size check against 64) and the field order (its own
 * dump string plus the payload offsets Radio=12, Sleep=18, TxPWOffset=27). */
struct Record {
    uint8_t addr[6];
    uint8_t voice[2];
    uint8_t codec[4];
    uint8_t radio[6];
    uint8_t sleep[7];
    uint8_t btftr[2];
    uint8_t txpw[3];
    uint8_t coex[6];
    uint8_t radio_ext[2];
    uint8_t txpw_ext[4];
    uint8_t r1[2];
    uint8_t r2[4];
    uint8_t r3[8];
    uint8_t r4[8];
};
static_assert(sizeof(Record) == 64, "NVRAM record is 64 bytes");

enum AddrState {
    kAddrStored = 0,   /* a real address is in NVRAM: use it as it is */
    kAddrZero,         /* 00:00:00:00:00:00 */
    kAddrPlaceholder,  /* the chip-id placeholder of the stock default table */
};

AddrState ClassifyAddress(const uint8_t addr[6]);

/* NVRAM order is display order (most significant octet first), the HCI
 * parameter is little-endian; the payload byte at index i is addr[5-i].  This
 * is the only place the order is reversed. */
void AddressToHciParam(const uint8_t addr[6], uint8_t out[6]);
void AddressFromHciParam(const uint8_t param[6], uint8_t addr[6]);

/* ------------------------------------------------------------------- input */

/* persist.mtk.wcn.combo.chipid, 10 x 500 ms, strtoul base 16.  No fallback:
 * the blob fails when the property is missing and so does this.  Returns 0 and
 * sets *chip_id, or -1. */
int ReadChipId(uint32_t *chip_id);

/* The NVRAM record, through libnvram (NVM_GetFileDesc on
 * AP_CFG_RDEB_FILE_BT_ADDR_LID, 1 record of 64 bytes).  Returns 0/-1. */
int ReadNvramRecord(Record *rec);

/* ----------------------------------------------------------------- command */

/* Mirrors HC_BT_HDR (8-byte header, data at +8) so that the frames this code
 * builds can be compared byte for byte with the blob's, and so that the HAL
 * glue can hand them to the H4 layer unchanged. */
enum {
    kMsgStackToHcHciCmd = 0x2000,
    kCmdBufferSize = 0x103,   /* the blob allocates 0x103 per command */
    kEventCommandComplete = 0x0E,
    kCmdStatusSuccess = 0,
    kCmdStatusFail = 1,
    kCmdStatusPending = 2,
    kCmdStatusTerminate = 3,
};

struct Command {
    uint16_t event;
    uint16_t len;
    uint16_t offset;
    uint16_t layer_specific;
    uint8_t data[kCmdBufferSize];
};

typedef bool (*BuildFn)(Command *cmd, const Record &rec);

struct Step {
    uint16_t opcode;
    BuildFn build;
};

/* The stock script, in the stock order (bt/SPEC-libbluetooth_mtk.md §5.2):
 * Reset is after the parameter commands and there is no 0xFC72, 0xFC22 or
 * 0x1804.  Index 0 is Read_BD_ADDR; it is never sent (see Sequencer::Start). */
extern const Step kScript[];
extern const int kScriptLen;

/* An upper bound on what one command frame can be, for the caller's buffer. */
static const size_t kMaxFrame = sizeof(Command) + 1;

/* --------------------------------------------------------------- transport */

/* Where the command frames go.  The HAL implements this over /dev/stpbt
 * (bt_session.cc); the tests implement it over the fake device. */
class Transport {
  public:
    virtual ~Transport() {}
    /* Writes one H4 frame (type byte + command) and returns what write()
     * returned, i.e. the frame length on success. */
    virtual size_t WriteCommand(const Command &cmd) = 0;
};

/* --------------------------------------------------------------- sequencer */

/* GORM_FW_Init_Thread (blob 0x23f4): walk the script, one command at a time,
 * wait for its completion, report the result exactly once.
 *
 * Two deliberate differences from the blob, both decided in bt/PLAN.md:
 *  - the wait is bounded (kCmdTimeoutMs) instead of pthread_cond_wait for ever,
 *    so a controller that does not answer cannot hang BT bring-up silently;
 *  - a missing or placeholder BD address stops the sequence instead of
 *    programming the built-in placeholder (delta 4: never write NVRAM). */
static const int kCmdTimeoutMs = 1000;

class Sequencer {
  public:
    typedef void (*DoneFn)(void *ctx, bool ok);

    Sequencer(Transport *transport, DoneFn done, void *ctx);
    ~Sequencer();

    /* Spawns the worker.  Fails only if the thread cannot be created, in which
     * case the completion callback runs (once) on this thread. */
    bool Start(const Record &rec, uint32_t chip_id);

    /* Wakes the worker and waits for it: what BT_Cleanup does with
     * SIGRTMIN + pthread_join, without the signal. */
    void Abort();
    void Join();

    /* Called from the reader thread for every incoming HCI event body.
     * Returns true when the event belonged to a command of ours and has been
     * consumed (the blob's per-command callback). */
    bool HandleEvent(const uint8_t *evt, size_t len);

  private:
    static void *ThreadEntry(void *self);
    void Run();
    bool WaitForCompletion(int index, uint16_t opcode);
    void Finish(bool ok);

    Transport *transport_;
    DoneFn done_;
    void *ctx_;
    Record rec_;
    uint32_t chip_id_;

    pthread_t thread_;
    bool thread_started_;
    pthread_mutex_t lock_;
    pthread_cond_t cond_;
    int status_;            /* kCmdStatus* */
    uint16_t pending_opcode_;
    bool finished_;
};

/* --------------------------------------------------------------------- log */

/* One place for the tag, so the host tests and the HAL log the same way. */
void LogInfo(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void LogError(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

}  // namespace ct07bt
