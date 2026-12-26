#include "usbd_midi_360.h"

#include <stdatomic.h>

#include "usbmidi_shared.h"
#include "xsdk/kernel.h"

enum {
    USBD_ORD_XBOX_KRNL_VERSION = 344u,
    USBD_ORD_ADD_DEVICE_COMPLETE = 740u,
    USBD_ORD_CANCEL_ASYNC_TRANSFER = 741u,
    USBD_ORD_OPEN_DEFAULT_ENDPOINT = 746u,
    USBD_ORD_OPEN_ENDPOINT = 747u,
    USBD_ORD_QUEUE_ASYNC_TRANSFER = 748u,
    USBD_ORD_QUEUE_CLOSE_DEFAULT_ENDPOINT = 749u,
    USBD_ORD_QUEUE_CLOSE_ENDPOINT = 750u,
    USBD_ORD_REMOVE_DEVICE_COMPLETE = 751u,
    USBD_ORD_REGISTER_DRIVER_OBJECT = 755u,
    USBD_ORD_UNREGISTER_DRIVER_OBJECT = 756u,
    USBD_ORD_GET_DEVICE_DESCRIPTOR = 759u,
    USBD_ORD_TITLE_DRIVER_RESET_UNREC_PORTS = 890u,
    USBD_ORD_KE_CALL_AND_BLOCK_ON_DPC_ROUTINE = 885u,
    USBD_ORD_TOTAL = 14u,

    USBD_TARGET_BUILD = 17559u,
    USBD_XFER_TYPE_BULK = 2u,
    USBD_DPC_CPU = 2u,
    USBD_CFG_DESC_MAX = 512u,
    USBD_BULK_IN_BUF_SIZE = 512u,
    USBD_DPC_DECODE_MAX = 32u,
    USBD_STATUS_UNSUCCESSFUL = (int32_t)0xC0000001u
};

typedef struct {
    uint16_t major;
    uint16_t minor;
    uint16_t build;
    uint16_t qfe;
} UsbdKrnlVersion;

_Static_assert(sizeof(UsbdKrnlVersion) == 8u, "UsbdKrnlVersion must be 8 bytes");

typedef void (*UsbdDpcRoutine)(void *dpc, void *deferred_ctx, void *arg1, void *arg2);

typedef struct {
    void (*UsbdAddDeviceComplete)(void *dev, int32_t status);
    void (*UsbdCancelAsyncTransfer)(UsbdTransfer *xfer);
    int32_t (*UsbdOpenDefaultEndpoint)(void *dev, void **ep_out);
    int32_t (*UsbdOpenEndpoint)(void *dev,
                                uint8_t xfer_type,
                                uint8_t ep_addr,
                                uint16_t max_pkt_size,
                                uint8_t interval,
                                void **ep_out);
    void (*UsbdQueueAsyncTransfer)(void *dev, UsbdTransfer *xfer);
    void (*UsbdQueueCloseDefaultEndpoint)(void *dev, UsbdCloseBlock *blk);
    void (*UsbdQueueCloseEndpoint)(void *dev, UsbdCloseBlock *blk);
    void (*UsbdRemoveDeviceComplete)(void *dev);
    void (*UsbdRegisterDriverObject)(UsbdClassDriver *drv);
    void (*UsbdUnregisterDriverObject)(UsbdClassDriver *drv);
    const uint8_t *(*UsbdGetDeviceDescriptor)(void *dev);
    void (*UsbdTitleDriverResetAllUnrecognizedPorts)(void *ctx);
    void (*KeCallAndBlockOnDpcRoutine)(UsbdDpcRoutine routine,
                                       void *deferred_ctx,
                                       uint32_t target_processor,
                                       void *arg1,
                                       void *arg2);
} UsbdFnTable;

typedef struct {
    _Atomic uint32_t initialized;
    _Atomic uint32_t ordinals_ok;
    _Atomic uint32_t ordinals_resolved;
    _Atomic uint32_t driver_registered;
    _Atomic uint32_t shutting_down;
    _Atomic uint32_t removing;
    _Atomic uint32_t cleanup_done;
    _Atomic uint32_t close_pending;
    _Atomic uint32_t rescan_pending;

    _Atomic uint32_t match_calls;
    _Atomic uint32_t match_hits;
    _Atomic uint16_t last_match_vid;
    _Atomic uint16_t last_match_pid;
    _Atomic uint8_t last_match_if_class;
    _Atomic uint8_t last_match_if_subclass;
    _Atomic uint8_t last_match_if_proto;

    _Atomic uint32_t add_calls;
    _Atomic uint32_t rem_calls;
    _Atomic uintptr_t active_dev;
    _Atomic uintptr_t pending_remove_dev;
    _Atomic uint32_t connected;
    _Atomic uint32_t ep0_open;
    _Atomic uint32_t bulk_in_open;
    _Atomic uint32_t ep0_inflight;
    _Atomic uint32_t bulk_in_inflight;

    _Atomic int32_t ep0_open_status;
    _Atomic uint32_t set_cfg_done;
    _Atomic int32_t set_cfg_status;
    _Atomic int32_t ep_in_open_status;

    _Atomic uint32_t rescan_req_count;
    _Atomic uint32_t rescan_done_count;

    _Atomic uint32_t desc_seq;
    bool dev_desc_valid;
    uint8_t dev_desc_raw[18];
    uint16_t vid;
    uint16_t pid;

    bool cfg_desc_valid;
    uint16_t cfg_desc_total_len;
    uint16_t cfg_desc_copied_len;
    bool cfg_parse_ok;
    uint8_t cfg_desc_raw[USBD_CFG_DESC_MAX];
    UsbMidiConfigInfo cfg_info;

    void *ep0;
    void *bulk_in_ep;
    uint32_t bulk_in_xfer_len;

    _Atomic uint32_t rx_ok;
    _Atomic uint32_t rx_err;
    _Atomic int32_t last_rx_status;
    _Atomic uint32_t last_rx_transferred;
    _Atomic uint32_t events_total;

    _Atomic uint32_t raw_seq;
    uint32_t last_raw_len;
    uint8_t last_raw[16];
} UsbdMidiState;

static UsbdFnTable g_fn;
static UsbdMidiState g_state;
static UsbdClassDriver g_driver;
static UsbMidiSharedState g_midi_shm;

static UsbdTransfer g_ep0_xfer;
static UsbdTransfer g_bulk_in_xfer;
static UsbdCloseBlock g_close_bulk_blk;
static UsbdCloseBlock g_close_ep0_blk;
static UsbdCloseBlock g_close_reject_blk;

__attribute__((aligned(4096))) static uint8_t g_rescan_ctx[0x1000];
__attribute__((aligned(4096))) static uint8_t g_bulk_in_buf[USBD_BULK_IN_BUF_SIZE];
static UsbMidiEvent g_dpc_evs[USBD_DPC_DECODE_MAX];

static void dpc_memzero(void *dst, size_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (size_t i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

static void dpc_memcpy(void *dst, const void *src, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static inline bool is_valid_kptr(const void *p) {
    uintptr_t v = (uintptr_t)p;
    return (v >= (uintptr_t)0x80000000u) && (v < (uintptr_t)0xF0000000u);
}

static bool resolve_fn(HANDLE hKernel, uint32_t ordinal, void *fn_out, uint32_t *resolved_count) {
    void *addr = NULL;
    NTSTATUS st = XexGetProcedureAddress(hKernel, ordinal, &addr);
    if (!NT_SUCCESS(st) || addr == NULL) {
        return false;
    }
    dpc_memcpy(fn_out, &addr, sizeof(addr));
    (*resolved_count)++;
    return true;
}

static void on_ep_closed(UsbdCloseBlock *blk, int32_t status) {
    (void)blk;
    (void)status;
    uint32_t prev = atomic_fetch_sub_explicit(&g_state.close_pending, 1u, memory_order_acq_rel);
    if (prev == 1u) {
        void *rdev =
            (void *)atomic_exchange_explicit(&g_state.pending_remove_dev, 0u, memory_order_acq_rel);
        if (is_valid_kptr(rdev)) {
            g_fn.UsbdRemoveDeviceComplete(rdev);
        }
        atomic_store_explicit(&g_state.active_dev, 0u, memory_order_release);
        atomic_store_explicit(&g_state.removing, 0u, memory_order_release);
        atomic_store_explicit(&g_state.cleanup_done, 1u, memory_order_release);
    }
}

static void on_ep0_reject_closed(UsbdCloseBlock *blk, int32_t status) {
    (void)status;
    void *dev = is_valid_kptr(blk) ? blk->context : NULL;
    atomic_store_explicit(&g_state.ep0_open, 0u, memory_order_release);
    atomic_store_explicit(&g_state.active_dev, 0u, memory_order_release);
    if (is_valid_kptr(dev)) {
        g_fn.UsbdAddDeviceComplete(dev, USBD_STATUS_UNSUCCESSFUL);
    }
}

static void on_bulk_in_done(UsbdTransfer *xfer, int32_t status) {
    if (!is_valid_kptr(xfer)) {
        atomic_store_explicit(&g_state.bulk_in_inflight, 0u, memory_order_release);
        return;
    }

    atomic_store_explicit(&g_state.last_rx_status, status, memory_order_relaxed);
    atomic_store_explicit(&g_state.last_rx_transferred, xfer->transferred, memory_order_relaxed);

    if (status == 0) {
        uint32_t rx_ok_now =
            atomic_fetch_add_explicit(&g_state.rx_ok, 1u, memory_order_relaxed) + 1u;
        atomic_fetch_add_explicit(&g_midi_shm.packets_rx, 1u, memory_order_relaxed);

        const bool active =
            (atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) == 0u) &&
            (atomic_load_explicit(&g_state.removing, memory_order_acquire) == 0u) &&
            (atomic_load_explicit(&g_state.active_dev, memory_order_acquire) != 0u) &&
            is_valid_kptr(g_state.bulk_in_ep) &&
            is_valid_kptr(xfer->context);

        if (active) {
            uint32_t nbytes =
                (xfer->transferred > 0u && xfer->transferred <= xfer->length)
                    ? xfer->transferred
                    : xfer->length;
            if (nbytes > USBD_BULK_IN_BUF_SIZE) {
                nbytes = USBD_BULK_IN_BUF_SIZE;
            }

            bool any_nonzero = false;
            for (uint32_t i = 0u; i < nbytes; ++i) {
                if (g_bulk_in_buf[i] != 0u) {
                    any_nonzero = true;
                    break;
                }
            }
            if (any_nonzero) {
                uint32_t seq = atomic_load_explicit(&g_state.raw_seq, memory_order_relaxed);
                atomic_store_explicit(&g_state.raw_seq, seq + 1u, memory_order_release);
                uint32_t copy_raw = (nbytes < 16u) ? nbytes : 16u;
                dpc_memzero(g_state.last_raw, sizeof(g_state.last_raw));
                dpc_memcpy(g_state.last_raw, g_bulk_in_buf, copy_raw);
                g_state.last_raw_len = nbytes;
                atomic_store_explicit(&g_state.raw_seq, seq + 2u, memory_order_release);
            }

            size_t nev = usbmidi_decode_buffer(
                g_bulk_in_buf, nbytes, (uint64_t)rx_ok_now, g_dpc_evs, USBD_DPC_DECODE_MAX);
            for (size_t i = 0u; i < nev; ++i) {
                if (usbmidi_shared_push(&g_midi_shm, &g_dpc_evs[i])) {
                    atomic_fetch_add_explicit(&g_state.events_total, 1u, memory_order_relaxed);
                }
            }

            void *dev = xfer->context;
            dpc_memzero(g_bulk_in_buf, sizeof(g_bulk_in_buf));
            dpc_memzero(&g_bulk_in_xfer, sizeof(g_bulk_in_xfer));
            g_bulk_in_xfer.context = dev;
            g_bulk_in_xfer.callback = on_bulk_in_done;
            g_bulk_in_xfer.endpoint = g_state.bulk_in_ep;
            g_bulk_in_xfer.flags = 1u; /* USBD_SHORT_TRANSFER_OK */
            g_bulk_in_xfer.buffer = g_bulk_in_buf;
            g_bulk_in_xfer.length = g_state.bulk_in_xfer_len;
            atomic_store_explicit(&g_state.bulk_in_inflight, 1u, memory_order_release);
            g_fn.UsbdQueueAsyncTransfer(dev, &g_bulk_in_xfer);
            return;
        }
    } else {
        atomic_fetch_add_explicit(&g_state.rx_err, 1u, memory_order_relaxed);
    }

    atomic_store_explicit(&g_state.bulk_in_inflight, 0u, memory_order_release);
}

static void on_set_config_done(UsbdTransfer *xfer, int32_t status) {
    atomic_store_explicit(&g_state.ep0_inflight, 0u, memory_order_release);
    atomic_store_explicit(&g_state.set_cfg_status, status, memory_order_release);
    atomic_store_explicit(&g_state.set_cfg_done, 1u, memory_order_release);

    void *dev = is_valid_kptr(xfer) ? xfer->context : NULL;
    if (!is_valid_kptr(dev)) {
        return;
    }

    const bool shutting =
        (atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) != 0u) ||
        (atomic_load_explicit(&g_state.removing, memory_order_acquire) != 0u);

    if (shutting || status < 0) {
        void *ep0 = g_state.ep0;
        g_state.ep0 = NULL;
        if (is_valid_kptr(ep0)) {
            dpc_memzero(&g_close_reject_blk, sizeof(g_close_reject_blk));
            g_close_reject_blk.context = dev;
            g_close_reject_blk.callback = on_ep0_reject_closed;
            g_close_reject_blk.endpoint = ep0;
            g_fn.UsbdQueueCloseDefaultEndpoint(dev, &g_close_reject_blk);
        } else {
            atomic_store_explicit(&g_state.ep0_open, 0u, memory_order_release);
            atomic_store_explicit(&g_state.active_dev, 0u, memory_order_release);
            g_fn.UsbdAddDeviceComplete(dev, (status < 0) ? status : USBD_STATUS_UNSUCCESSFUL);
        }
        return;
    }

    void *bulk_in_ep = NULL;
    uint16_t mps = g_state.cfg_info.bulk_in_mps;
    if (mps == 0u) {
        mps = 64u;
    }

    int32_t ep_st = g_fn.UsbdOpenEndpoint(
        dev, USBD_XFER_TYPE_BULK, g_state.cfg_info.bulk_in_ep, mps, 0u, &bulk_in_ep);
    atomic_store_explicit(&g_state.ep_in_open_status, ep_st, memory_order_release);

    if (ep_st >= 0 && is_valid_kptr(bulk_in_ep)) {
        g_state.bulk_in_ep = bulk_in_ep;
        atomic_store_explicit(&g_state.bulk_in_open, 1u, memory_order_release);
    } else {
        bulk_in_ep = NULL;
    }

    g_fn.UsbdAddDeviceComplete(dev, 0);

    if (bulk_in_ep != NULL &&
        atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) == 0u &&
        atomic_load_explicit(&g_state.removing, memory_order_acquire) == 0u &&
        is_valid_kptr(g_state.bulk_in_ep)) {
        uint32_t xfer_len = (mps >= 4u && mps <= 512u) ? (uint32_t)mps : 64u;
        g_state.bulk_in_xfer_len = xfer_len;
        atomic_store_explicit(&g_state.connected, 1u, memory_order_release);
        atomic_store_explicit(&g_midi_shm.device_connected, 1u, memory_order_release);

        dpc_memzero(g_bulk_in_buf, sizeof(g_bulk_in_buf));
        dpc_memzero(&g_bulk_in_xfer, sizeof(g_bulk_in_xfer));
        g_bulk_in_xfer.context = dev;
        g_bulk_in_xfer.callback = on_bulk_in_done;
        g_bulk_in_xfer.endpoint = bulk_in_ep;
        g_bulk_in_xfer.flags = 1u; /* USBD_SHORT_TRANSFER_OK */
        g_bulk_in_xfer.buffer = g_bulk_in_buf;
        g_bulk_in_xfer.length = xfer_len;
        atomic_store_explicit(&g_state.bulk_in_inflight, 1u, memory_order_release);
        g_fn.UsbdQueueAsyncTransfer(dev, &g_bulk_in_xfer);
    }
}

static int midi_match_cb(const uint8_t *iface_desc,
                         const uint8_t *dev_desc,
                         UsbdClassDriver *drv) {
    (void)drv;
    atomic_fetch_add_explicit(&g_state.match_calls, 1u, memory_order_relaxed);

    if (is_valid_kptr(dev_desc)) {
        uint16_t vid = usbmidi_read_u16_le(&dev_desc[8]);
        uint16_t pid = usbmidi_read_u16_le(&dev_desc[10]);
        atomic_store_explicit(&g_state.last_match_vid, vid, memory_order_relaxed);
        atomic_store_explicit(&g_state.last_match_pid, pid, memory_order_relaxed);
    }
    if (is_valid_kptr(iface_desc) && iface_desc[0] >= 9u && iface_desc[1] == 0x04u) {
        atomic_store_explicit(&g_state.last_match_if_class, iface_desc[5], memory_order_relaxed);
        atomic_store_explicit(&g_state.last_match_if_subclass, iface_desc[6], memory_order_relaxed);
        atomic_store_explicit(&g_state.last_match_if_proto, iface_desc[7], memory_order_relaxed);
    }

    const bool ok =
        (atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) == 0u) &&
        (atomic_load_explicit(&g_state.active_dev, memory_order_acquire) == 0u) &&
        is_valid_kptr(iface_desc) &&
        (iface_desc[0] >= 9u) &&
        (iface_desc[1] == 0x04u) &&
        (iface_desc[5] == 0x01u) &&
        (iface_desc[6] == 0x03u);

    if (ok) {
        atomic_fetch_add_explicit(&g_state.match_hits, 1u, memory_order_relaxed);
        return 1;
    }
    return 0;
}

static void midi_add_device_cb(void *dev) {
    atomic_fetch_add_explicit(&g_state.add_calls, 1u, memory_order_relaxed);

    if (!is_valid_kptr(dev)) {
        return;
    }
    if (atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) != 0u ||
        atomic_load_explicit(&g_state.active_dev, memory_order_acquire) != 0u) {
        g_fn.UsbdAddDeviceComplete(dev, USBD_STATUS_UNSUCCESSFUL);
        return;
    }

    atomic_store_explicit(&g_state.active_dev, (uintptr_t)dev, memory_order_release);
    atomic_store_explicit(&g_state.pending_remove_dev, 0u, memory_order_release);
    atomic_store_explicit(&g_state.connected, 0u, memory_order_release);
    atomic_store_explicit(&g_midi_shm.device_connected, 0u, memory_order_release);
    atomic_store_explicit(&g_state.ep0_open, 0u, memory_order_release);
    atomic_store_explicit(&g_state.bulk_in_open, 0u, memory_order_release);
    atomic_store_explicit(&g_state.ep0_inflight, 0u, memory_order_release);
    atomic_store_explicit(&g_state.bulk_in_inflight, 0u, memory_order_release);
    atomic_store_explicit(&g_state.set_cfg_done, 0u, memory_order_release);
    atomic_store_explicit(&g_state.set_cfg_status, 0, memory_order_release);
    atomic_store_explicit(&g_state.ep0_open_status, 0, memory_order_release);
    atomic_store_explicit(&g_state.ep_in_open_status, 0, memory_order_release);
    g_state.ep0 = NULL;
    g_state.bulk_in_ep = NULL;
    g_state.bulk_in_xfer_len = 0u;

    uint32_t dseq = atomic_load_explicit(&g_state.desc_seq, memory_order_relaxed);
    atomic_store_explicit(&g_state.desc_seq, dseq + 1u, memory_order_release);

    g_state.dev_desc_valid = false;
    dpc_memzero(g_state.dev_desc_raw, sizeof(g_state.dev_desc_raw));
    g_state.vid = 0u;
    g_state.pid = 0u;

    g_state.cfg_desc_valid = false;
    g_state.cfg_desc_total_len = 0u;
    g_state.cfg_desc_copied_len = 0u;
    g_state.cfg_parse_ok = false;
    dpc_memzero(g_state.cfg_desc_raw, sizeof(g_state.cfg_desc_raw));
    dpc_memzero(&g_state.cfg_info, sizeof(g_state.cfg_info));

    const uint8_t *dev_desc = g_fn.UsbdGetDeviceDescriptor(dev);
    if (is_valid_kptr(dev_desc)) {
        dpc_memcpy(g_state.dev_desc_raw, dev_desc, 18u);
        g_state.dev_desc_valid = true;
        g_state.vid = usbmidi_read_u16_le(&g_state.dev_desc_raw[8]);
        g_state.pid = usbmidi_read_u16_le(&g_state.dev_desc_raw[10]);
        g_midi_shm.vid = g_state.vid;
        g_midi_shm.pid = g_state.pid;

        const uint8_t *cfg_desc = dev_desc + 0x14;
        if (is_valid_kptr(cfg_desc) && cfg_desc[0] == 9u && cfg_desc[1] == 2u) {
            uint16_t total_len = usbmidi_read_u16_le(&cfg_desc[2]);
            uint16_t copy_len = (total_len > USBD_CFG_DESC_MAX) ? USBD_CFG_DESC_MAX : total_len;
            g_state.cfg_desc_total_len = total_len;
            g_state.cfg_desc_copied_len = copy_len;
            if (copy_len >= 9u) {
                dpc_memcpy(g_state.cfg_desc_raw, cfg_desc, copy_len);
                g_state.cfg_desc_valid = true;
                g_state.cfg_parse_ok =
                    usbmidi_parse_config_desc(g_state.cfg_desc_raw, copy_len, &g_state.cfg_info);
                if (g_state.cfg_parse_ok && g_state.cfg_info.found) {
                    g_midi_shm.max_power_ma = g_state.cfg_info.max_power_ma;
                }
            }
        }
    }

    atomic_store_explicit(&g_state.desc_seq, dseq + 2u, memory_order_release);

    if (g_state.cfg_parse_ok && g_state.cfg_info.found && g_state.cfg_info.has_bulk_in) {
        void *ep0 = NULL;
        int32_t ep0_st = g_fn.UsbdOpenDefaultEndpoint(dev, &ep0);
        atomic_store_explicit(&g_state.ep0_open_status, ep0_st, memory_order_release);
        if (ep0_st >= 0 && is_valid_kptr(ep0)) {
            g_state.ep0 = ep0;
            atomic_store_explicit(&g_state.ep0_open, 1u, memory_order_release);

            dpc_memzero(&g_ep0_xfer, sizeof(g_ep0_xfer));
            g_ep0_xfer.context = dev;
            g_ep0_xfer.callback = on_set_config_done;
            g_ep0_xfer.endpoint = ep0;
            g_ep0_xfer.flags = 0u;
            g_ep0_xfer.buffer = NULL;
            g_ep0_xfer.length = 0u;
            g_ep0_xfer.setup[0] = 0x00u;
            g_ep0_xfer.setup[1] = 0x09u;
            g_ep0_xfer.setup[2] = g_state.cfg_info.config_value;
            g_ep0_xfer.setup[3] = 0x00u;
            g_ep0_xfer.setup[4] = 0x00u;
            g_ep0_xfer.setup[5] = 0x00u;
            g_ep0_xfer.setup[6] = 0x00u;
            g_ep0_xfer.setup[7] = 0x00u;
            atomic_store_explicit(&g_state.ep0_inflight, 1u, memory_order_release);
            g_fn.UsbdQueueAsyncTransfer(dev, &g_ep0_xfer);
            return;
        }
    }

    atomic_store_explicit(&g_state.active_dev, 0u, memory_order_release);
    g_fn.UsbdAddDeviceComplete(dev, USBD_STATUS_UNSUCCESSFUL);
}

static void cleanup_device_on_dpc(void *dev, bool from_remove_cb) {
    atomic_store_explicit(&g_state.connected, 0u, memory_order_release);
    atomic_store_explicit(&g_midi_shm.device_connected, 0u, memory_order_release);
    atomic_store_explicit(&g_state.removing, 1u, memory_order_release);

    if (atomic_load_explicit(&g_state.bulk_in_inflight, memory_order_acquire) != 0u) {
        g_fn.UsbdCancelAsyncTransfer(&g_bulk_in_xfer);
        atomic_store_explicit(&g_state.bulk_in_inflight, 0u, memory_order_release);
    }
    if (atomic_load_explicit(&g_state.ep0_inflight, memory_order_acquire) != 0u) {
        g_fn.UsbdCancelAsyncTransfer(&g_ep0_xfer);
        atomic_store_explicit(&g_state.ep0_inflight, 0u, memory_order_release);
    }

    void *bulk_ep = g_state.bulk_in_ep;
    void *ep0 = g_state.ep0;
    g_state.bulk_in_ep = NULL;
    g_state.ep0 = NULL;
    atomic_store_explicit(&g_state.bulk_in_open, 0u, memory_order_release);
    atomic_store_explicit(&g_state.ep0_open, 0u, memory_order_release);

    uint32_t closes = 0u;
    if (is_valid_kptr(bulk_ep)) {
        closes++;
    }
    if (is_valid_kptr(ep0)) {
        closes++;
    }

    if (!from_remove_cb && is_valid_kptr(dev)) {
        /* Detach our title-mode class driver pointer from the kernel device node
         * (verified at 0x800D6F98 / 0x800D66B4) so unplugging after title exit
         * calls UsbdRemoveDeviceComplete cleanly instead of jumping into unmapped 0x82xxxxxx. */
        volatile uint32_t *dev_drv_slot = (volatile uint32_t *)((uintptr_t)dev + 4u);
        if (*dev_drv_slot == (uint32_t)(uintptr_t)&g_driver) {
            *dev_drv_slot = 0u;
        }
    }

    if (closes > 0u && is_valid_kptr(dev)) {
        if (from_remove_cb) {
            atomic_store_explicit(&g_state.pending_remove_dev, (uintptr_t)dev, memory_order_release);
        }
        atomic_fetch_add_explicit(&g_state.close_pending, closes, memory_order_acq_rel);
        if (is_valid_kptr(bulk_ep)) {
            dpc_memzero(&g_close_bulk_blk, sizeof(g_close_bulk_blk));
            g_close_bulk_blk.context = dev;
            g_close_bulk_blk.callback = on_ep_closed;
            g_close_bulk_blk.endpoint = bulk_ep;
            g_fn.UsbdQueueCloseEndpoint(dev, &g_close_bulk_blk);
        }
        if (is_valid_kptr(ep0)) {
            dpc_memzero(&g_close_ep0_blk, sizeof(g_close_ep0_blk));
            g_close_ep0_blk.context = dev;
            g_close_ep0_blk.callback = on_ep_closed;
            g_close_ep0_blk.endpoint = ep0;
            g_fn.UsbdQueueCloseDefaultEndpoint(dev, &g_close_ep0_blk);
        }
        return;
    }

    if (from_remove_cb && is_valid_kptr(dev)) {
        g_fn.UsbdRemoveDeviceComplete(dev);
    }

    atomic_store_explicit(&g_state.active_dev, 0u, memory_order_release);
    atomic_store_explicit(&g_state.removing, 0u, memory_order_release);

    if (!from_remove_cb &&
        atomic_load_explicit(&g_state.close_pending, memory_order_acquire) == 0u) {
        atomic_store_explicit(&g_state.cleanup_done, 1u, memory_order_release);
    }
}

static void midi_remove_device_cb(void *dev) {
    atomic_fetch_add_explicit(&g_state.rem_calls, 1u, memory_order_relaxed);

    if (!is_valid_kptr(dev)) {
        return;
    }

    uintptr_t cur = atomic_load_explicit(&g_state.active_dev, memory_order_acquire);
    if ((uintptr_t)dev != cur) {
        g_fn.UsbdRemoveDeviceComplete(dev);
        return;
    }

    cleanup_device_on_dpc(dev, true);
}

static void rescan_dpc_routine(void *dpc, void *deferred_ctx, void *arg1, void *arg2) {
    (void)dpc;
    (void)deferred_ctx;
    (void)arg1;
    (void)arg2;

    if (atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) == 0u) {
        dpc_memzero(g_rescan_ctx, sizeof(g_rescan_ctx));
        g_fn.UsbdTitleDriverResetAllUnrecognizedPorts(g_rescan_ctx);
        atomic_fetch_add_explicit(&g_state.rescan_done_count, 1u, memory_order_relaxed);
    }
    atomic_store_explicit(&g_state.rescan_pending, 0u, memory_order_release);
}

static void cleanup_dpc_routine(void *dpc, void *deferred_ctx, void *arg1, void *arg2) {
    (void)dpc;
    (void)deferred_ctx;
    (void)arg1;
    (void)arg2;

    if (atomic_load_explicit(&g_state.removing, memory_order_acquire) != 0u) {
        if (atomic_load_explicit(&g_state.close_pending, memory_order_acquire) == 0u) {
            atomic_store_explicit(&g_state.cleanup_done, 1u, memory_order_release);
        }
        return;
    }

    void *dev = (void *)atomic_load_explicit(&g_state.active_dev, memory_order_acquire);
    if (is_valid_kptr(dev) || is_valid_kptr(g_state.bulk_in_ep) || is_valid_kptr(g_state.ep0) ||
        atomic_load_explicit(&g_state.bulk_in_inflight, memory_order_acquire) != 0u ||
        atomic_load_explicit(&g_state.ep0_inflight, memory_order_acquire) != 0u) {
        cleanup_device_on_dpc(dev, false);
    } else if (atomic_load_explicit(&g_state.close_pending, memory_order_acquire) == 0u) {
        atomic_store_explicit(&g_state.cleanup_done, 1u, memory_order_release);
    }
}

bool usbd_midi_init(void *kernel_handle, bool build_is_17559) {
    dpc_memzero(&g_fn, sizeof(g_fn));
    dpc_memzero(&g_state, sizeof(g_state));
    dpc_memzero(&g_driver, sizeof(g_driver));
    dpc_memzero(&g_ep0_xfer, sizeof(g_ep0_xfer));
    dpc_memzero(&g_bulk_in_xfer, sizeof(g_bulk_in_xfer));
    dpc_memzero(&g_close_bulk_blk, sizeof(g_close_bulk_blk));
    dpc_memzero(&g_close_ep0_blk, sizeof(g_close_ep0_blk));
    dpc_memzero(&g_close_reject_blk, sizeof(g_close_reject_blk));
    dpc_memzero(g_rescan_ctx, sizeof(g_rescan_ctx));
    dpc_memzero(g_bulk_in_buf, sizeof(g_bulk_in_buf));

    usbmidi_shared_init(&g_midi_shm);

    HANDLE hKernel = (HANDLE)(uintptr_t)kernel_handle;
    if (hKernel == 0u || !build_is_17559) {
        return false;
    }

    /* Verify Kernel 17559 directly via XboxKrnlVersion (344) before touching USBD. */
    void *ver_addr = NULL;
    if (!NT_SUCCESS(XexGetProcedureAddress(hKernel, USBD_ORD_XBOX_KRNL_VERSION, &ver_addr)) ||
        ver_addr == NULL) {
        return false;
    }
    const volatile UsbdKrnlVersion *kv = (const volatile UsbdKrnlVersion *)ver_addr;
    if (kv->build != USBD_TARGET_BUILD) {
        return false;
    }

    uint32_t resolved = 1u; /* 344 already resolved and verified */
    bool ok = true;
    ok &= resolve_fn(hKernel, USBD_ORD_ADD_DEVICE_COMPLETE, &g_fn.UsbdAddDeviceComplete, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_CANCEL_ASYNC_TRANSFER, &g_fn.UsbdCancelAsyncTransfer, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_OPEN_DEFAULT_ENDPOINT, &g_fn.UsbdOpenDefaultEndpoint, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_OPEN_ENDPOINT, &g_fn.UsbdOpenEndpoint, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_QUEUE_ASYNC_TRANSFER, &g_fn.UsbdQueueAsyncTransfer, &resolved);
    ok &= resolve_fn(
        hKernel, USBD_ORD_QUEUE_CLOSE_DEFAULT_ENDPOINT, &g_fn.UsbdQueueCloseDefaultEndpoint, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_QUEUE_CLOSE_ENDPOINT, &g_fn.UsbdQueueCloseEndpoint, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_REMOVE_DEVICE_COMPLETE, &g_fn.UsbdRemoveDeviceComplete, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_REGISTER_DRIVER_OBJECT, &g_fn.UsbdRegisterDriverObject, &resolved);
    ok &= resolve_fn(
        hKernel, USBD_ORD_UNREGISTER_DRIVER_OBJECT, &g_fn.UsbdUnregisterDriverObject, &resolved);
    ok &= resolve_fn(hKernel, USBD_ORD_GET_DEVICE_DESCRIPTOR, &g_fn.UsbdGetDeviceDescriptor, &resolved);
    ok &= resolve_fn(hKernel,
                     USBD_ORD_TITLE_DRIVER_RESET_UNREC_PORTS,
                     &g_fn.UsbdTitleDriverResetAllUnrecognizedPorts,
                     &resolved);
    ok &= resolve_fn(hKernel,
                     USBD_ORD_KE_CALL_AND_BLOCK_ON_DPC_ROUTINE,
                     &g_fn.KeCallAndBlockOnDpcRoutine,
                     &resolved);

    atomic_store_explicit(&g_state.ordinals_resolved, resolved, memory_order_relaxed);
    atomic_store_explicit(&g_state.ordinals_ok, ok ? 1u : 0u, memory_order_relaxed);
    if (!ok) {
        return false;
    }

    g_driver.flink = NULL;
    g_driver.blink = NULL;
    g_driver.flags = 0u;
    g_driver.add_device = midi_add_device_cb;
    g_driver.remove_device = midi_remove_device_cb;
    g_driver.match = midi_match_cb;
    g_driver.after_event = NULL;

    atomic_store_explicit(&g_state.initialized, 1u, memory_order_release);
    g_fn.UsbdRegisterDriverObject(&g_driver);
    atomic_store_explicit(&g_state.driver_registered, 1u, memory_order_release);

    return true;
}

void usbd_midi_trigger_rescan(void) {
    if (atomic_load_explicit(&g_state.initialized, memory_order_acquire) == 0u ||
        atomic_load_explicit(&g_state.driver_registered, memory_order_acquire) == 0u ||
        atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) != 0u ||
        g_fn.KeCallAndBlockOnDpcRoutine == NULL) {
        return;
    }

    atomic_fetch_add_explicit(&g_state.rescan_req_count, 1u, memory_order_relaxed);
    if (atomic_exchange_explicit(&g_state.rescan_pending, 1u, memory_order_acq_rel) == 0u) {
        g_fn.KeCallAndBlockOnDpcRoutine(rescan_dpc_routine, NULL, USBD_DPC_CPU, NULL, NULL);
        atomic_store_explicit(&g_state.rescan_pending, 0u, memory_order_release);
    }
}

void usbd_midi_shutdown(void) {
    if (atomic_load_explicit(&g_state.initialized, memory_order_acquire) == 0u) {
        atomic_store_explicit(&g_state.cleanup_done, 1u, memory_order_release);
        return;
    }

    atomic_store_explicit(&g_state.shutting_down, 1u, memory_order_release);
    atomic_store_explicit(&g_state.cleanup_done, 0u, memory_order_release);

    if (atomic_exchange_explicit(&g_state.driver_registered, 0u, memory_order_acq_rel) != 0u &&
        g_fn.UsbdUnregisterDriverObject != NULL) {
        g_fn.UsbdUnregisterDriverObject(&g_driver);
    }

    if (g_fn.KeCallAndBlockOnDpcRoutine != NULL) {
        g_fn.KeCallAndBlockOnDpcRoutine(cleanup_dpc_routine, NULL, USBD_DPC_CPU, NULL, NULL);
    } else {
        atomic_store_explicit(&g_state.cleanup_done, 1u, memory_order_release);
    }
}

bool usbd_midi_is_cleanup_done(void) {
    return atomic_load_explicit(&g_state.cleanup_done, memory_order_acquire) != 0u;
}

void usbd_midi_get_snapshot(UsbdMidiSnapshot *out) {
    if (out == NULL) {
        return;
    }
    dpc_memzero(out, sizeof(*out));

    out->initialized = atomic_load_explicit(&g_state.initialized, memory_order_acquire) != 0u;
    out->ordinals_ok = atomic_load_explicit(&g_state.ordinals_ok, memory_order_acquire) != 0u;
    out->ordinals_resolved = atomic_load_explicit(&g_state.ordinals_resolved, memory_order_relaxed);
    out->ordinals_total = USBD_ORD_TOTAL;
    out->driver_registered =
        atomic_load_explicit(&g_state.driver_registered, memory_order_acquire) != 0u;
    out->shutting_down = atomic_load_explicit(&g_state.shutting_down, memory_order_acquire) != 0u;

    out->match_calls = atomic_load_explicit(&g_state.match_calls, memory_order_relaxed);
    out->match_hits = atomic_load_explicit(&g_state.match_hits, memory_order_relaxed);
    out->last_match_vid = atomic_load_explicit(&g_state.last_match_vid, memory_order_relaxed);
    out->last_match_pid = atomic_load_explicit(&g_state.last_match_pid, memory_order_relaxed);
    out->last_match_if_class =
        atomic_load_explicit(&g_state.last_match_if_class, memory_order_relaxed);
    out->last_match_if_subclass =
        atomic_load_explicit(&g_state.last_match_if_subclass, memory_order_relaxed);
    out->last_match_if_proto =
        atomic_load_explicit(&g_state.last_match_if_proto, memory_order_relaxed);

    out->add_calls = atomic_load_explicit(&g_state.add_calls, memory_order_relaxed);
    out->rem_calls = atomic_load_explicit(&g_state.rem_calls, memory_order_relaxed);
    out->active_dev = atomic_load_explicit(&g_state.active_dev, memory_order_acquire) != 0u;
    out->connected = atomic_load_explicit(&g_state.connected, memory_order_acquire) != 0u;
    out->ep0_open = atomic_load_explicit(&g_state.ep0_open, memory_order_acquire) != 0u;
    out->bulk_in_open = atomic_load_explicit(&g_state.bulk_in_open, memory_order_acquire) != 0u;
    out->bulk_in_inflight =
        atomic_load_explicit(&g_state.bulk_in_inflight, memory_order_acquire) != 0u;

    out->ep0_open_status = atomic_load_explicit(&g_state.ep0_open_status, memory_order_acquire);
    out->set_cfg_done = atomic_load_explicit(&g_state.set_cfg_done, memory_order_acquire) != 0u;
    out->set_cfg_status = atomic_load_explicit(&g_state.set_cfg_status, memory_order_acquire);
    out->ep_in_open_status = atomic_load_explicit(&g_state.ep_in_open_status, memory_order_acquire);

    out->rescan_req_count = atomic_load_explicit(&g_state.rescan_req_count, memory_order_relaxed);
    out->rescan_done_count = atomic_load_explicit(&g_state.rescan_done_count, memory_order_relaxed);

    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        uint32_t s1 = atomic_load_explicit(&g_state.desc_seq, memory_order_acquire);
        if ((s1 & 1u) != 0u) {
            continue;
        }
        out->dev_desc_valid = g_state.dev_desc_valid;
        dpc_memcpy(out->dev_desc_raw, g_state.dev_desc_raw, sizeof(out->dev_desc_raw));
        out->vid = g_state.vid;
        out->pid = g_state.pid;
        out->cfg_desc_valid = g_state.cfg_desc_valid;
        out->cfg_desc_total_len = g_state.cfg_desc_total_len;
        out->cfg_desc_copied_len = g_state.cfg_desc_copied_len;
        out->cfg_parse_ok = g_state.cfg_parse_ok;
        dpc_memcpy(&out->cfg_info, &g_state.cfg_info, sizeof(out->cfg_info));
        uint32_t s2 = atomic_load_explicit(&g_state.desc_seq, memory_order_acquire);
        if (s1 == s2) {
            break;
        }
    }

    out->rx_ok = atomic_load_explicit(&g_state.rx_ok, memory_order_relaxed);
    out->rx_err = atomic_load_explicit(&g_state.rx_err, memory_order_relaxed);
    out->last_rx_status = atomic_load_explicit(&g_state.last_rx_status, memory_order_relaxed);
    out->last_rx_transferred =
        atomic_load_explicit(&g_state.last_rx_transferred, memory_order_relaxed);
    out->events_total = atomic_load_explicit(&g_state.events_total, memory_order_relaxed);
    out->events_dropped = atomic_load_explicit(&g_midi_shm.events_dropped, memory_order_relaxed);

    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        uint32_t r1 = atomic_load_explicit(&g_state.raw_seq, memory_order_acquire);
        if ((r1 & 1u) != 0u) {
            continue;
        }
        out->raw_seq = r1;
        out->last_raw_len = g_state.last_raw_len;
        dpc_memcpy(out->last_raw, g_state.last_raw, sizeof(out->last_raw));
        uint32_t r2 = atomic_load_explicit(&g_state.raw_seq, memory_order_acquire);
        if (r1 == r2) {
            break;
        }
    }
}

bool usbd_midi_pop_event(UsbMidiEvent *out) {
    return usbmidi_shared_pop(&g_midi_shm, out);
}

UsbMidiSharedState *usbd_midi_get_shared_state(void) {
    return &g_midi_shm;
}
