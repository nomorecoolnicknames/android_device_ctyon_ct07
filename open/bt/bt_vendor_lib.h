/*
 * ABI of the vendor library the generic AOSP Bluetooth HAL loads.
 *
 * This is the subset of $T/system/bt/hci/include/bt_vendor_lib.h (and the
 * copy the generic HAL includes, $T/hardware/interfaces/bluetooth/1.0/default/
 * bt_vendor_lib.h) that the interface in vendor_interface.cc uses.  The
 * values and field order are the A11 ones; on ILP32 the callback table is 40
 * bytes and the interface table is 16 bytes.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/cdefs.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BT_VND_OP_POWER_CTRL = 0,
    BT_VND_OP_FW_CFG = 1,
    BT_VND_OP_SCO_CFG = 2,
    BT_VND_OP_USERIAL_OPEN = 3,
    BT_VND_OP_USERIAL_CLOSE = 4,
    BT_VND_OP_GET_LPM_IDLE_TIMEOUT = 5,
    BT_VND_OP_LPM_SET_MODE = 6,
    BT_VND_OP_LPM_WAKE_SET_STATE = 7,
    BT_VND_OP_SET_AUDIO_STATE = 8,
    BT_VND_OP_EPILOG = 9,
    BT_VND_OP_A2DP_OFFLOAD_START = 10,
    BT_VND_OP_A2DP_OFFLOAD_STOP = 11,
} bt_vendor_opcode_t;

typedef enum {
    BT_VND_PWR_OFF = 0,
    BT_VND_PWR_ON = 1,
} bt_vendor_power_state_t;

typedef enum {
    CH_CMD = 0,
    CH_EVT = 1,
    CH_ACL_OUT = 2,
    CH_ACL_IN = 3,
    CH_MAX = 4,
} bt_vendor_hci_channels_t;

typedef enum {
    BT_VND_LPM_DISABLE = 0,
    BT_VND_LPM_ENABLE = 1,
} bt_vendor_lpm_mode_t;

typedef enum {
    BT_VND_LPM_WAKE_ASSERT = 0,
    BT_VND_LPM_WAKE_DEASSERT = 1,
} bt_vendor_lpm_wake_state_t;

typedef enum {
    BT_VND_OP_RESULT_SUCCESS = 0,
    BT_VND_OP_RESULT_FAIL = 1,
} bt_vendor_op_result_t;

typedef struct {
    uint16_t handle;
    uint16_t peer_codec;
    uint16_t state;
} bt_vendor_op_audio_state_t;

typedef void (*cfg_result_cb)(bt_vendor_op_result_t result);
typedef void* (*malloc_cb)(int size);
typedef void (*mdealloc_cb)(void* p_buf);
typedef void (*tINT_CMD_CBACK)(void* p_mem);
typedef uint8_t (*cmd_xmit_cb)(uint16_t opcode, void* p_buf,
                               tINT_CMD_CBACK p_cback);
typedef void (*cfg_a2dp_cb)(bt_vendor_op_result_t result, bt_vendor_opcode_t op,
                            uint8_t bta_av_handle);

typedef struct {
    size_t size;
    cfg_result_cb fwcfg_cb;
    cfg_result_cb scocfg_cb;
    cfg_result_cb lpm_cb;
    cfg_result_cb audio_state_cb;
    malloc_cb alloc;
    mdealloc_cb dealloc;
    cmd_xmit_cb xmit_cb;
    cfg_result_cb epilog_cb;
    cfg_a2dp_cb a2dp_offload_cb;
} bt_vendor_callbacks_t;

typedef struct {
    size_t size;
    int (*init)(const bt_vendor_callbacks_t* p_cb, unsigned char* local_bdaddr);
    int (*op)(bt_vendor_opcode_t opcode, void* param);
    void (*cleanup)(void);
} bt_vendor_interface_t;

typedef struct {
    uint16_t event;
    uint16_t len;
    uint16_t offset;
    uint16_t layer_specific;
    uint8_t data[];
} HC_BT_HDR;

extern const bt_vendor_interface_t BLUETOOTH_VENDOR_LIB_INTERFACE;

#ifdef __cplusplus
}
#endif
