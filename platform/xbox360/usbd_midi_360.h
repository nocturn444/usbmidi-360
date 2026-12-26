#ifndef USBMIDI_360_H
#define USBMIDI_360_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "usbmidi_proto.h"
#include "usbmidi_shared.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Verified Retail Kernel 17559 USBD ABI Struct Layouts (PPC32 Big-Endian).
 */
typedef struct UsbdClassDriver UsbdClassDriver;
typedef struct UsbdTransfer UsbdTransfer;
typedef struct UsbdCloseBlock UsbdCloseBlock;

struct UsbdClassDriver {
    UsbdClassDriver *flink;
    UsbdClassDriver *blink;
    uint32_t flags;
    void (*add_device)(void *dev);
    void (*remove_device)(void *dev);
    int (*match)(const uint8_t *iface_desc, const uint8_t *dev_desc, UsbdClassDriver *drv);
    void (*after_event)(void *dev, uint32_t evt, void *arg);
};

struct UsbdTransfer {
    void *context;
    void (*callback)(UsbdTransfer *xfer, int32_t status);
    void *endpoint;
    void *next;
    uint8_t flags;
    uint8_t cancelled;
    uint8_t hc_index;
    uint8_t dev_index;
    void *buffer;
    uint32_t length;
    uint32_t transferred;
    uint8_t setup[8];
    uint32_t reserved[4];
};

struct UsbdCloseBlock {
    void *context;
    void (*callback)(UsbdCloseBlock *blk, int32_t status);
    void *endpoint;
    void *next;
    uint8_t pad0;
    uint8_t pad1;
    uint8_t hc_index;
    uint8_t dev_index;
    uint32_t reserved;
};

#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4
_Static_assert(sizeof(UsbdClassDriver) == 28u, "UsbdClassDriver must be 28 bytes on PPC32");
_Static_assert(offsetof(UsbdClassDriver, flink) == 0x00u, "UsbdClassDriver.flink offset");
_Static_assert(offsetof(UsbdClassDriver, blink) == 0x04u, "UsbdClassDriver.blink offset");
_Static_assert(offsetof(UsbdClassDriver, flags) == 0x08u, "UsbdClassDriver.flags offset");
_Static_assert(offsetof(UsbdClassDriver, add_device) == 0x0Cu, "UsbdClassDriver.add_device offset");
_Static_assert(offsetof(UsbdClassDriver, remove_device) == 0x10u, "UsbdClassDriver.remove_device offset");
_Static_assert(offsetof(UsbdClassDriver, match) == 0x14u, "UsbdClassDriver.match offset");
_Static_assert(offsetof(UsbdClassDriver, after_event) == 0x18u, "UsbdClassDriver.after_event offset");

_Static_assert(sizeof(UsbdTransfer) == 56u, "UsbdTransfer must be 56 bytes on PPC32");
_Static_assert(offsetof(UsbdTransfer, context) == 0x00u, "UsbdTransfer.context offset");
_Static_assert(offsetof(UsbdTransfer, callback) == 0x04u, "UsbdTransfer.callback offset");
_Static_assert(offsetof(UsbdTransfer, endpoint) == 0x08u, "UsbdTransfer.endpoint offset");
_Static_assert(offsetof(UsbdTransfer, next) == 0x0Cu, "UsbdTransfer.next offset");
_Static_assert(offsetof(UsbdTransfer, flags) == 0x10u, "UsbdTransfer.flags offset");
_Static_assert(offsetof(UsbdTransfer, cancelled) == 0x11u, "UsbdTransfer.cancelled offset");
_Static_assert(offsetof(UsbdTransfer, hc_index) == 0x12u, "UsbdTransfer.hc_index offset");
_Static_assert(offsetof(UsbdTransfer, dev_index) == 0x13u, "UsbdTransfer.dev_index offset");
_Static_assert(offsetof(UsbdTransfer, buffer) == 0x14u, "UsbdTransfer.buffer offset");
_Static_assert(offsetof(UsbdTransfer, length) == 0x18u, "UsbdTransfer.length offset");
_Static_assert(offsetof(UsbdTransfer, transferred) == 0x1Cu, "UsbdTransfer.transferred offset");
_Static_assert(offsetof(UsbdTransfer, setup) == 0x20u, "UsbdTransfer.setup offset");
_Static_assert(offsetof(UsbdTransfer, reserved) == 0x28u, "UsbdTransfer.reserved offset");

_Static_assert(sizeof(UsbdCloseBlock) == 24u, "UsbdCloseBlock must be 24 bytes on PPC32");
_Static_assert(offsetof(UsbdCloseBlock, context) == 0x00u, "UsbdCloseBlock.context offset");
_Static_assert(offsetof(UsbdCloseBlock, callback) == 0x04u, "UsbdCloseBlock.callback offset");
_Static_assert(offsetof(UsbdCloseBlock, endpoint) == 0x08u, "UsbdCloseBlock.endpoint offset");
_Static_assert(offsetof(UsbdCloseBlock, next) == 0x0Cu, "UsbdCloseBlock.next offset");
_Static_assert(offsetof(UsbdCloseBlock, pad0) == 0x10u, "UsbdCloseBlock.pad0 offset");
_Static_assert(offsetof(UsbdCloseBlock, pad1) == 0x11u, "UsbdCloseBlock.pad1 offset");
_Static_assert(offsetof(UsbdCloseBlock, hc_index) == 0x12u, "UsbdCloseBlock.hc_index offset");
_Static_assert(offsetof(UsbdCloseBlock, dev_index) == 0x13u, "UsbdCloseBlock.dev_index offset");
_Static_assert(offsetof(UsbdCloseBlock, reserved) == 0x14u, "UsbdCloseBlock.reserved offset");
#endif

typedef struct {
    bool initialized;
    bool ordinals_ok;
    uint32_t ordinals_resolved;
    uint32_t ordinals_total;
    bool driver_registered;
    bool shutting_down;

    uint32_t match_calls;
    uint32_t match_hits;
    uint16_t last_match_vid;
    uint16_t last_match_pid;
    uint8_t last_match_if_class;
    uint8_t last_match_if_subclass;
    uint8_t last_match_if_proto;

    uint32_t add_calls;
    uint32_t rem_calls;
    bool active_dev;
    bool connected;
    bool ep0_open;
    bool bulk_in_open;
    bool bulk_in_inflight;

    int32_t ep0_open_status;
    bool set_cfg_done;
    int32_t set_cfg_status;
    int32_t ep_in_open_status;

    uint32_t rescan_req_count;
    uint32_t rescan_done_count;

    bool dev_desc_valid;
    uint8_t dev_desc_raw[18];
    uint16_t vid;
    uint16_t pid;

    bool cfg_desc_valid;
    uint16_t cfg_desc_total_len;
    uint16_t cfg_desc_copied_len;
    bool cfg_parse_ok;
    UsbMidiConfigInfo cfg_info;

    uint32_t rx_ok;
    uint32_t rx_err;
    int32_t last_rx_status;
    uint32_t last_rx_transferred;
    uint32_t events_total;
    uint32_t events_dropped;

    uint32_t raw_seq;
    uint32_t last_raw_len;
    uint8_t last_raw[16];
} UsbdMidiSnapshot;

bool usbd_midi_init(void *kernel_handle, bool build_is_17559);
void usbd_midi_trigger_rescan(void);
void usbd_midi_shutdown(void);
bool usbd_midi_is_cleanup_done(void);
void usbd_midi_get_snapshot(UsbdMidiSnapshot *out);
bool usbd_midi_pop_event(UsbMidiEvent *out);
UsbMidiSharedState *usbd_midi_get_shared_state(void);

#ifdef __cplusplus
}
#endif

#endif /* USBMIDI_360_H */
