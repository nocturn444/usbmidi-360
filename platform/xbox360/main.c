#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <time.h>

#include "usbmidi_proto.h"
#include "usbmidi_shared.h"
#include "usbd_midi_360.h"
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/text.h"
#include "xsdk/thread.h"
#include "xsdk/xam.h"

enum {
    POC_DISPLAY_BUFFERS = 2u,
    POC_SWAP_INTERVAL = 1u,
    POC_BEGIN_TIMEOUT_MS = 5000u,
    POC_FENCE_TIMEOUT_MS = 1000u,
    POC_INPUT_PORTS = 4,
    POC_BACK_HOLD_US = 3000000ULL,
    POC_SHUTDOWN_TIMEOUT_US = 500000ULL,
    POC_TARGET_BUILD = 17559u,
    POC_ORD_XBOX_KRNL_VERSION = 344u,
    POC_ORD_USBD_IS_DEVICE_AUTHENTICATED = 745u,
    POC_USBD_SEC_PATCH_LI_R3_1 = 0x38600001u,
    POC_USBD_SEC_PATCH_BLR = 0x4E800020u,
    POC_MIDI_LOG_LINES = 10u,
    POC_MIDI_FILE_LOG_CAP = 24u
};

enum {
    POC_USBD_CLASS_LIST_HEAD = 0x801A8048u,
    POC_USBD_CLASS_WALK_MAX = 8u,
    POC_USBD_UNREC_TABLE_ADDR = 0x801A7FA0u,
    POC_USBD_UNREC_ENTRIES = 20u
};

static const uint64_t POC_UNREC_POLL_US = 250000ULL;

typedef struct {
    uint16_t major;
    uint16_t minor;
    uint16_t build;
    uint16_t qfe;
} XboxKrnlVersionInfo;

_Static_assert(sizeof(XboxKrnlVersionInfo) == 8u, "XboxKrnlVersionInfo must be 8 bytes");

typedef struct {
    uint32_t hub_node;
    uint32_t port_mask;
} UsbdUnrecPortEntry;

_Static_assert(sizeof(UsbdUnrecPortEntry) == 8u, "UsbdUnrecPortEntry must be 8 bytes");

typedef struct {
    uint32_t ordinal;
    const char *name;
    void *addr;
    NTSTATUS status;
    bool ok;
} KernelExportProbe;

static struct timespec g_boot_ts;

/* newlib clock() relies on times(); keep in main.c (first object in link). */
clock_t times(struct tms *buf) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double elapsed_s = (double)(now.tv_sec - g_boot_ts.tv_sec) +
                       (double)(now.tv_nsec - g_boot_ts.tv_nsec) / 1e9;
    if (elapsed_s < 0.0) {
        elapsed_s = 0.0;
    }
    const clock_t ticks = (clock_t)(elapsed_s * (double)CLOCKS_PER_SEC);
    if (buf != NULL) {
        buf->tms_utime = ticks;
        buf->tms_stime = 0;
        buf->tms_cutime = 0;
        buf->tms_cstime = 0;
    }
    return ticks;
}

static uint64_t poc_monotonic_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

static inline bool poc_is_valid_kptr(uint32_t val) {
    return (val & 0xFF000000u) == 0x80000000u;
}

static const char *const k_aurora_paths[] = {
    "usb:\\Apps\\Aurora\\Aurora.xex",
    "usb1:\\Apps\\Aurora\\Aurora.xex",
    "hdd:\\Apps\\Aurora\\Aurora.xex"
};

static KernelExportProbe g_probes[] = {
    { 740u, "UsbdAddDeviceComplete",                    NULL, 0, false },
    { 741u, "UsbdCancelAsyncTransfer",                  NULL, 0, false },
    { 744u, "UsbdGetEndpointDescriptor",                NULL, 0, false },
    { 745u, "UsbdIsDeviceAuthenticated",                NULL, 0, false },
    { 746u, "UsbdOpenDefaultEndpoint",                  NULL, 0, false },
    { 747u, "UsbdOpenEndpoint",                         NULL, 0, false },
    { 748u, "UsbdQueueAsyncTransfer",                   NULL, 0, false },
    { 749u, "UsbdQueueCloseDefaultEndpoint",            NULL, 0, false },
    { 750u, "UsbdQueueCloseEndpoint",                   NULL, 0, false },
    { 751u, "UsbdRemoveDeviceComplete",                 NULL, 0, false },
    { 755u, "UsbdRegisterDriverObject",                 NULL, 0, false },
    { 756u, "UsbdUnregisterDriverObject",               NULL, 0, false },
    { 759u, "UsbdGetDeviceDescriptor",                  NULL, 0, false },
    { 890u, "UsbdTitleDriverResetAllUnrecognizedPorts", NULL, 0, false },
    { 885u, "KeCallAndBlockOnDpcRoutine",               NULL, 0, false }
};

enum { POC_PROBE_COUNT = (uint32_t)(sizeof(g_probes) / sizeof(g_probes[0])) };

static UsbMidiSharedState g_selftest_shm;

typedef struct {
    bool probed;
    uint32_t nonzero_count;
    uint32_t poll_seq;
    UsbdUnrecPortEntry entries[POC_USBD_UNREC_ENTRIES];
} UnrecPortSnapshot;

typedef struct {
    bool kernel_ok;
    uint32_t kernel_rc;
    HANDLE kernel_handle;

    bool ver_ok;
    void *ver_addr;
    XboxKrnlVersionInfo ver;
    bool build_is_17559;

    uint32_t probes_ok;

    bool auth_read_ok;
    void *auth_addr;
    uint32_t auth_insn0;
    uint32_t auth_insn1;
    bool usbd_sec_patched;

    bool class_list_probed;
    uint32_t class_flink;
    uint32_t class_blink;
    bool class_ptrs_valid;
    uint32_t class_driver_count;
    bool class_hit_cap;
    uint32_t class_nodes[2];

    bool selftest_ok;
    char selftest_detail[160];
} PocDiagReport;

typedef struct {
    uint32_t color;
    char text[128];
} MidiUiLine;

typedef struct {
    uint32_t total_logged_ui;
    uint32_t total_logged_file;
    uint32_t count;
    MidiUiLine lines[POC_MIDI_LOG_LINES];
} MidiUiLog;

typedef struct {
    uint32_t last_match_calls;
    uint32_t last_match_hits;
    uint32_t last_add_calls;
    uint32_t last_rem_calls;
    uint32_t last_rx_err;
    bool logged_desc;
    bool logged_set_cfg;
    bool logged_connected;
} MilestoneTracker;

typedef struct {
    bool exit_requested;
    uint32_t hold_pct;
} InputAction;

static void run_big_endian_selftest(PocDiagReport *rep) {
    static const uint8_t k_cfg_desc[] = {
        /* Config Descriptor (9) */
        0x09u, 0x02u, 0x3Eu, 0x00u, 0x02u, 0x01u, 0x00u, 0x80u, 0x32u,
        /* Interface 0: AudioControl (9) */
        0x09u, 0x04u, 0x00u, 0x00u, 0x00u, 0x01u, 0x01u, 0x00u, 0x00u,
        /* Interface 1: MIDIStreaming (9) */
        0x09u, 0x04u, 0x01u, 0x00u, 0x02u, 0x01u, 0x03u, 0x00u, 0x00u,
        /* CS_INTERFACE MS_HEADER (7) */
        0x07u, 0x24u, 0x01u, 0x00u, 0x01u, 0x29u, 0x00u,
        /* Standard MS Bulk IN Endpoint (9): 0x81, MPS = 512 (0x0200 LE) */
        0x09u, 0x05u, 0x81u, 0x02u, 0x00u, 0x02u, 0x00u, 0x00u, 0x00u,
        /* CS_ENDPOINT MS_GENERAL (5): 1 embedded IN jack */
        0x05u, 0x25u, 0x01u, 0x01u, 0x01u,
        /* Standard MS Bulk OUT Endpoint (9): 0x02, MPS = 64 (0x0040 LE) */
        0x09u, 0x05u, 0x02u, 0x02u, 0x40u, 0x00u, 0x00u, 0x00u, 0x00u,
        /* CS_ENDPOINT MS_GENERAL (5): 1 embedded OUT jack */
        0x05u, 0x25u, 0x01u, 0x01u, 0x02u
    };

    UsbMidiConfigInfo cfg;
    bool cfg_ok = usbmidi_parse_config_desc(k_cfg_desc, sizeof(k_cfg_desc), &cfg);
    bool cfg_match = cfg_ok && cfg.found &&
                     cfg.config_value == 1u &&
                     cfg.max_power_ma == 100u &&
                     !cfg.exceeds_500ma &&
                     cfg.interface_number == 1u &&
                     cfg.alt_setting == 0u &&
                     cfg.has_bulk_in &&
                     cfg.bulk_in_ep == 0x81u &&
                     cfg.bulk_in_mps == 512u &&
                     cfg.has_bulk_out &&
                     cfg.bulk_out_ep == 0x02u &&
                     cfg.bulk_out_mps == 64u &&
                     cfg.num_emb_in_jacks == 1u;

    static const uint8_t k_midi_buf[] = {
        0x00u, 0x00u, 0x00u, 0x00u,
        0x11u, 0x00u, 0x00u, 0x00u,
        0x09u, 0x90u, 0x3Cu, 0x64u,
        0x1Bu, 0xB2u, 0x01u, 0x7Fu,
        0x0Eu, 0xE0u, 0x00u, 0x40u,
        0x08u, 0x80u, 0x3Cu, 0x00u
    };

    UsbMidiEvent decoded[8];
    memset(decoded, 0, sizeof(decoded));
    size_t dec_n = usbmidi_decode_buffer(k_midi_buf, sizeof(k_midi_buf), 123456ULL, decoded, 8u);
    bool dec_match = (dec_n == 4u) &&
                     decoded[0].timestamp_us == 123456ULL &&
                     decoded[0].status == 0x90u && decoded[0].data1 == 0x3Cu &&
                     decoded[0].data2 == 0x64u && decoded[0].cable == 0u &&
                     decoded[1].status == 0xB2u && decoded[1].data1 == 0x01u &&
                     decoded[1].data2 == 0x7Fu && decoded[1].cable == 1u &&
                     decoded[2].status == 0xE0u && decoded[2].data1 == 0x00u &&
                     decoded[2].data2 == 0x40u && decoded[2].cable == 0u &&
                     decoded[3].status == 0x80u && decoded[3].data1 == 0x3Cu &&
                     decoded[3].data2 == 0x00u && decoded[3].cable == 0u;

    usbmidi_shared_init(&g_selftest_shm);
    bool shm_valid = usbmidi_shared_is_valid(&g_selftest_shm);
    size_t pushed = 0u;
    for (size_t i = 0u; i < dec_n; ++i) {
        if (usbmidi_shared_push(&g_selftest_shm, &decoded[i])) {
            pushed++;
        }
    }
    bool count_ok = (usbmidi_shared_count(&g_selftest_shm) == 4u);

    size_t popped = 0u;
    bool pop_match = true;
    for (size_t i = 0u; i < dec_n; ++i) {
        UsbMidiEvent ev;
        memset(&ev, 0, sizeof(ev));
        if (!usbmidi_shared_pop(&g_selftest_shm, &ev)) {
            pop_match = false;
            break;
        }
        if (ev.timestamp_us != decoded[i].timestamp_us ||
            ev.status != decoded[i].status ||
            ev.data1 != decoded[i].data1 ||
            ev.data2 != decoded[i].data2 ||
            ev.cable != decoded[i].cable) {
            pop_match = false;
            break;
        }
        popped++;
    }
    UsbMidiEvent extra_ev;
    bool empty_after = (usbmidi_shared_count(&g_selftest_shm) == 0u) &&
                       !usbmidi_shared_pop(&g_selftest_shm, &extra_ev);

    rep->selftest_ok = cfg_match && dec_match && shm_valid &&
                       (pushed == 4u) && count_ok && pop_match &&
                       (popped == 4u) && empty_after;

    snprintf(rep->selftest_detail, sizeof(rep->selftest_detail),
             "cfg=%s pwr=%umA ep=0x%02X mps=%u dec=%u/4 spsc=%u/4",
             cfg_match ? "OK" : "FAIL",
             (unsigned)cfg.max_power_ma,
             (unsigned)cfg.bulk_in_ep,
             (unsigned)cfg.bulk_in_mps,
             (unsigned)dec_n,
             (unsigned)popped);
}

static void inspect_class_driver_list_ro(PocDiagReport *rep) {
    if (!rep->build_is_17559) {
        xsdk_log_write("usbmidi-360: 0x%08X class-driver probe SKIPPED (Build != 17559)",
                       (unsigned)POC_USBD_CLASS_LIST_HEAD);
        return;
    }

    const volatile uint32_t *head =
        (const volatile uint32_t *)(uintptr_t)POC_USBD_CLASS_LIST_HEAD;
    rep->class_list_probed = true;
    rep->class_flink = head[0];
    rep->class_blink = head[1];
    rep->class_ptrs_valid = poc_is_valid_kptr(rep->class_flink) &&
                            poc_is_valid_kptr(rep->class_blink);
    rep->class_driver_count = 0u;
    rep->class_hit_cap = false;
    rep->class_nodes[0] = 0u;
    rep->class_nodes[1] = 0u;

    if (rep->class_ptrs_valid) {
        uint32_t cur = rep->class_flink;
        while (rep->class_driver_count < POC_USBD_CLASS_WALK_MAX) {
            if (cur == POC_USBD_CLASS_LIST_HEAD || cur == 0u ||
                !poc_is_valid_kptr(cur) || (cur & 3u) != 0u) {
                break;
            }
            if (rep->class_driver_count < 2u) {
                rep->class_nodes[rep->class_driver_count] = cur;
            }
            rep->class_driver_count++;

            const volatile uint32_t *node = (const volatile uint32_t *)(uintptr_t)cur;
            uint32_t next = node[0];
            if (next == cur) {
                break;
            }
            cur = next;
        }
        if (rep->class_driver_count == POC_USBD_CLASS_WALK_MAX &&
            cur != POC_USBD_CLASS_LIST_HEAD && cur != 0u &&
            poc_is_valid_kptr(cur)) {
            rep->class_hit_cap = true;
        }
    }

    xsdk_log_write("usbmidi-360: UsbdSelectClassDriver (0x%08X): flink=0x%08X blink=0x%08X valid=%s count=%u%s node0=0x%08X node1=0x%08X",
                   (unsigned)POC_USBD_CLASS_LIST_HEAD,
                   (unsigned)rep->class_flink,
                   (unsigned)rep->class_blink,
                   rep->class_ptrs_valid ? "YES" : "NO",
                   (unsigned)rep->class_driver_count,
                   rep->class_hit_cap ? "+" : "",
                   (unsigned)rep->class_nodes[0],
                   (unsigned)rep->class_nodes[1]);
}

static void poll_unrecognized_ports_ro(const PocDiagReport *rep, UnrecPortSnapshot *snap) {
    if (!rep->build_is_17559) {
        return;
    }

    const volatile UsbdUnrecPortEntry *table =
        (const volatile UsbdUnrecPortEntry *)(uintptr_t)POC_USBD_UNREC_TABLE_ADDR;

    uint32_t nz = 0u;
    for (uint32_t i = 0u; i < POC_USBD_UNREC_ENTRIES; ++i) {
        uint32_t hub = table[i].hub_node;
        uint32_t mask = table[i].port_mask;
        snap->entries[i].hub_node = hub;
        snap->entries[i].port_mask = mask;
        if (hub != 0u || mask != 0u) {
            nz++;
        }
    }
    snap->probed = true;
    snap->nonzero_count = nz;
    snap->poll_seq++;
}

static void log_unrec_ports_snapshot(const UnrecPortSnapshot *snap, bool is_initial, uint32_t prev_count) {
    if (!snap->probed) {
        return;
    }

    if (is_initial) {
        xsdk_log_write("usbmidi-360: UnrecPortTable (0x%08X) initial: %u/%u non-zero",
                       (unsigned)POC_USBD_UNREC_TABLE_ADDR,
                       (unsigned)snap->nonzero_count,
                       (unsigned)POC_USBD_UNREC_ENTRIES);
    } else {
        xsdk_log_write("usbmidi-360: UnrecPortTable (0x%08X) count changed: %u -> %u",
                       (unsigned)POC_USBD_UNREC_TABLE_ADDR,
                       (unsigned)prev_count,
                       (unsigned)snap->nonzero_count);
    }

    for (uint32_t i = 0u; i < POC_USBD_UNREC_ENTRIES; ++i) {
        if (snap->entries[i].hub_node != 0u || snap->entries[i].port_mask != 0u) {
            xsdk_log_write("usbmidi-360:   unrec[%02u] hub_node=0x%08X port_mask=0x%08X",
                           (unsigned)i,
                           (unsigned)snap->entries[i].hub_node,
                           (unsigned)snap->entries[i].port_mask);
        }
    }
}

static void run_diagnostics(PocDiagReport *rep, UnrecPortSnapshot *unrec) {
    memset(rep, 0, sizeof(*rep));
    memset(unrec, 0, sizeof(*unrec));

    HANDLE hKernel = 0u;
    uint32_t mod_rc = XexGetModuleHandle("xboxkrnl.exe", &hKernel);
    rep->kernel_rc = mod_rc;
    rep->kernel_handle = hKernel;
    rep->kernel_ok = (mod_rc == 0u && hKernel != 0u);

    xsdk_log_write("usbmidi-360: Live USB-MIDI 1.0 Monitor (title 0x82000000)");
    xsdk_log_write("usbmidi-360: XexGetModuleHandle(\"xboxkrnl.exe\") rc=0x%08X handle=0x%08X",
                   (unsigned)mod_rc, (unsigned)hKernel);

    if (rep->kernel_ok) {
        void *ver_ptr = NULL;
        NTSTATUS ver_st = XexGetProcedureAddress(hKernel, POC_ORD_XBOX_KRNL_VERSION, &ver_ptr);
        rep->ver_addr = ver_ptr;
        if (NT_SUCCESS(ver_st) && ver_ptr != NULL) {
            const volatile XboxKrnlVersionInfo *kv = (const volatile XboxKrnlVersionInfo *)ver_ptr;
            rep->ver.major = kv->major;
            rep->ver.minor = kv->minor;
            rep->ver.build = kv->build;
            rep->ver.qfe = kv->qfe;
            rep->ver_ok = true;
            rep->build_is_17559 = (rep->ver.build == POC_TARGET_BUILD);
            xsdk_log_write("usbmidi-360: XboxKrnlVersion (ord %u @ 0x%08X): %u.%u.%u.%u (Build==17559: %s)",
                           (unsigned)POC_ORD_XBOX_KRNL_VERSION,
                           (unsigned)(uintptr_t)ver_ptr,
                           (unsigned)rep->ver.major,
                           (unsigned)rep->ver.minor,
                           (unsigned)rep->ver.build,
                           (unsigned)rep->ver.qfe,
                           rep->build_is_17559 ? "YES" : "NO");
        } else {
            xsdk_log_write("usbmidi-360: XboxKrnlVersion (ord %u) failed: status=0x%08X",
                           (unsigned)POC_ORD_XBOX_KRNL_VERSION, (unsigned)ver_st);
        }

        for (uint32_t i = 0u; i < POC_PROBE_COUNT; ++i) {
            void *fn_addr = NULL;
            NTSTATUS st = XexGetProcedureAddress(hKernel, g_probes[i].ordinal, &fn_addr);
            g_probes[i].addr = fn_addr;
            g_probes[i].status = st;
            g_probes[i].ok = (NT_SUCCESS(st) && fn_addr != NULL);
            if (g_probes[i].ok) {
                rep->probes_ok++;
            }
            xsdk_log_write("usbmidi-360: ord %3u %-42s -> %s 0x%08X (status=0x%08X)",
                           (unsigned)g_probes[i].ordinal,
                           g_probes[i].name,
                           g_probes[i].ok ? "OK  " : "FAIL",
                           (unsigned)(uintptr_t)fn_addr,
                           (unsigned)st);
        }
        xsdk_log_write("usbmidi-360: USBD/kernel exports resolved: %u/%u OK",
                       (unsigned)rep->probes_ok, (unsigned)POC_PROBE_COUNT);

        for (uint32_t i = 0u; i < POC_PROBE_COUNT; ++i) {
            if (g_probes[i].ordinal == POC_ORD_USBD_IS_DEVICE_AUTHENTICATED &&
                g_probes[i].ok &&
                (((uintptr_t)g_probes[i].addr) & 3u) == 0u) {
                const volatile uint32_t *insns = (const volatile uint32_t *)g_probes[i].addr;
                rep->auth_addr = g_probes[i].addr;
                rep->auth_insn0 = insns[0];
                rep->auth_insn1 = insns[1];
                rep->auth_read_ok = true;
                rep->usbd_sec_patched = (rep->auth_insn0 == POC_USBD_SEC_PATCH_LI_R3_1 &&
                                         rep->auth_insn1 == POC_USBD_SEC_PATCH_BLR);
                break;
            }
        }
        if (rep->auth_read_ok) {
            xsdk_log_write("usbmidi-360: UsbdIsDeviceAuthenticated (745 @ 0x%08X): [0]=0x%08X [1]=0x%08X -> %s",
                           (unsigned)(uintptr_t)rep->auth_addr,
                           (unsigned)rep->auth_insn0,
                           (unsigned)rep->auth_insn1,
                           rep->usbd_sec_patched ? "PATCHED (UsbdSecPatch active)" : "UNPATCHED (stock)");
        } else {
            xsdk_log_write("usbmidi-360: UsbdIsDeviceAuthenticated (745) unavailable for read-only inspection");
        }

        inspect_class_driver_list_ro(rep);
        if (rep->build_is_17559) {
            poll_unrecognized_ports_ro(rep, unrec);
            log_unrec_ports_snapshot(unrec, true, 0u);
        } else {
            xsdk_log_write("usbmidi-360: 0x%08X unrec-port probe SKIPPED (Build != 17559)",
                           (unsigned)POC_USBD_UNREC_TABLE_ADDR);
        }
    }

    run_big_endian_selftest(rep);
    xsdk_log_write("usbmidi-360: PPC BIG-ENDIAN SELF-TEST: %s (%s)",
                   rep->selftest_ok ? "PASS" : "FAIL",
                   rep->selftest_detail);
}

static void format_midi_note(uint8_t note, char out[8]) {
    static const char *const k_notes[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    const uint8_t n = (uint8_t)(note & 0x7Fu);
    const int oct = (int)(n / 12u) - 1;
    snprintf(out, 8u, "%s%d", k_notes[n % 12u], oct);
}

static void format_midi_event(const UsbMidiEvent *ev,
                              uint32_t seq,
                              char *out,
                              size_t out_sz,
                              uint32_t *out_color) {
    const uint8_t st = (uint8_t)(ev->status & 0xF0u);
    const uint8_t ch = (uint8_t)((ev->status & 0x0Fu) + 1u);
    const uint8_t cab = (uint8_t)(ev->cable & 0x0Fu);
    char note_str[8];

    switch (st) {
    case 0x90u:
        format_midi_note(ev->data1, note_str);
        if (ev->data2 == 0u) {
            *out_color = 0xFF9FB4CCu;
            snprintf(out, out_sz, "#%04u cab=%u ch=%2u NOTE OFF %-4s (n=%3u) vel=  0",
                     (unsigned)seq, (unsigned)cab, (unsigned)ch, note_str, (unsigned)ev->data1);
        } else {
            *out_color = 0xFF8CFF9Eu;
            snprintf(out, out_sz, "#%04u cab=%u ch=%2u NOTE ON  %-4s (n=%3u) vel=%3u",
                     (unsigned)seq, (unsigned)cab, (unsigned)ch, note_str,
                     (unsigned)ev->data1, (unsigned)ev->data2);
        }
        break;
    case 0x80u:
        format_midi_note(ev->data1, note_str);
        *out_color = 0xFF9FB4CCu;
        snprintf(out, out_sz, "#%04u cab=%u ch=%2u NOTE OFF %-4s (n=%3u) vel=%3u",
                 (unsigned)seq, (unsigned)cab, (unsigned)ch, note_str,
                 (unsigned)ev->data1, (unsigned)ev->data2);
        break;
    case 0xA0u:
        format_midi_note(ev->data1, note_str);
        *out_color = 0xFF7CE8FFu;
        snprintf(out, out_sz, "#%04u cab=%u ch=%2u POLY AT  %-4s (n=%3u) val=%3u",
                 (unsigned)seq, (unsigned)cab, (unsigned)ch, note_str,
                 (unsigned)ev->data1, (unsigned)ev->data2);
        break;
    case 0xB0u:
        *out_color = 0xFFFFE082u;
        snprintf(out, out_sz, "#%04u cab=%u ch=%2u CC       cc=%3u val=%3u",
                 (unsigned)seq, (unsigned)cab, (unsigned)ch,
                 (unsigned)ev->data1, (unsigned)ev->data2);
        break;
    case 0xC0u:
        *out_color = 0xFFD2A8FFu;
        snprintf(out, out_sz, "#%04u cab=%u ch=%2u PROG CHG pgm=%3u",
                 (unsigned)seq, (unsigned)cab, (unsigned)ch, (unsigned)ev->data1);
        break;
    case 0xD0u:
        *out_color = 0xFF7CE8FFu;
        snprintf(out, out_sz, "#%04u cab=%u ch=%2u CHAN AT  val=%3u",
                 (unsigned)seq, (unsigned)cab, (unsigned)ch, (unsigned)ev->data1);
        break;
    case 0xE0u: {
        const uint16_t raw14 =
            (uint16_t)(((uint16_t)(ev->data2 & 0x7Fu) << 7u) | (uint16_t)(ev->data1 & 0x7Fu));
        const int32_t bend = (int32_t)raw14 - 8192;
        *out_color = 0xFFFFB86Cu;
        snprintf(out, out_sz, "#%04u cab=%u ch=%2u PITCH    bend=%+5d (0x%04X)",
                 (unsigned)seq, (unsigned)cab, (unsigned)ch, (int)bend, (unsigned)raw14);
        break;
    }
    default:
        *out_color = 0xFFE6EEF8u;
        snprintf(out, out_sz, "#%04u cab=%u ch=%2u RAW      st=0x%02X d1=0x%02X d2=0x%02X",
                 (unsigned)seq, (unsigned)cab, (unsigned)ch,
                 (unsigned)ev->status, (unsigned)ev->data1, (unsigned)ev->data2);
        break;
    }
}

static void push_midi_ui_log(MidiUiLog *log, const UsbMidiEvent *ev) {
    log->total_logged_ui++;

    MidiUiLine entry;
    memset(&entry, 0, sizeof(entry));
    format_midi_event(ev, log->total_logged_ui, entry.text, sizeof(entry.text), &entry.color);

    if (log->count < POC_MIDI_LOG_LINES) {
        log->lines[log->count] = entry;
        log->count++;
    } else {
        memmove(&log->lines[0], &log->lines[1],
                (POC_MIDI_LOG_LINES - 1u) * sizeof(log->lines[0]));
        log->lines[POC_MIDI_LOG_LINES - 1u] = entry;
    }

    if (log->total_logged_file < POC_MIDI_FILE_LOG_CAP) {
        log->total_logged_file++;
        xsdk_log_write("usbmidi-360: MIDI %s", entry.text);
    }
}

static void log_driver_milestones(const UsbdMidiSnapshot *snap, MilestoneTracker *tr) {
    if (snap->match_hits != tr->last_match_hits ||
        (snap->match_calls != tr->last_match_calls && tr->last_match_calls == 0u)) {
        xsdk_log_write("usbmidi-360: MATCH calls=%u hits=%u last=%04X:%04X IF=%02X/%02X/%02X",
                       (unsigned)snap->match_calls,
                       (unsigned)snap->match_hits,
                       (unsigned)snap->last_match_vid,
                       (unsigned)snap->last_match_pid,
                       (unsigned)snap->last_match_if_class,
                       (unsigned)snap->last_match_if_subclass,
                       (unsigned)snap->last_match_if_proto);
        tr->last_match_calls = snap->match_calls;
        tr->last_match_hits = snap->match_hits;
    }

    if (snap->add_calls != tr->last_add_calls) {
        xsdk_log_write("usbmidi-360: ADD_DEVICE #%u ep0_st=0x%08X",
                       (unsigned)snap->add_calls,
                       (unsigned)snap->ep0_open_status);
        tr->last_add_calls = snap->add_calls;
        tr->logged_desc = false;
        tr->logged_set_cfg = false;
        tr->logged_connected = false;
    }

    if (!tr->logged_desc && snap->dev_desc_valid) {
        const UsbMidiConfigInfo *c = &snap->cfg_info;
        xsdk_log_write("usbmidi-360: DESC VID:PID=%04X:%04X cfg_total=%u parse=%s found=%d cfg=%u pwr=%umA IF=%u/%u BulkIN=0x%02X(mps=%u) BulkOUT=0x%02X(mps=%u) jacks=%u",
                       (unsigned)snap->vid,
                       (unsigned)snap->pid,
                       (unsigned)snap->cfg_desc_total_len,
                       snap->cfg_parse_ok ? "OK" : "FAIL",
                       c->found ? 1 : 0,
                       (unsigned)c->config_value,
                       (unsigned)c->max_power_ma,
                       (unsigned)c->interface_number,
                       (unsigned)c->alt_setting,
                       (unsigned)c->bulk_in_ep,
                       (unsigned)c->bulk_in_mps,
                       (unsigned)c->bulk_out_ep,
                       (unsigned)c->bulk_out_mps,
                       (unsigned)c->num_emb_in_jacks);
        tr->logged_desc = true;
    }

    if (!tr->logged_set_cfg && snap->set_cfg_done) {
        xsdk_log_write("usbmidi-360: SET_CFG status=0x%08X ep_in_st=0x%08X open=%d",
                       (unsigned)snap->set_cfg_status,
                       (unsigned)snap->ep_in_open_status,
                       snap->bulk_in_open ? 1 : 0);
        tr->logged_set_cfg = true;
    }

    if (!tr->logged_connected && snap->connected) {
        xsdk_log_write("usbmidi-360: CONNECTED Bulk IN streaming active (ep=0x%02X mps=%u)",
                       (unsigned)snap->cfg_info.bulk_in_ep,
                       (unsigned)snap->cfg_info.bulk_in_mps);
        tr->logged_connected = true;
    }

    if (snap->rem_calls != tr->last_rem_calls) {
        xsdk_log_write("usbmidi-360: REMOVE_DEVICE #%u (rx_ok=%u rx_err=%u events=%u)",
                       (unsigned)snap->rem_calls,
                       (unsigned)snap->rx_ok,
                       (unsigned)snap->rx_err,
                       (unsigned)snap->events_total);
        tr->last_rem_calls = snap->rem_calls;
    }

    if (snap->rx_err != tr->last_rx_err) {
        if (snap->rx_err <= 5u) {
            xsdk_log_write("usbmidi-360: Bulk IN rx_err=%u last_rx_status=0x%08X",
                           (unsigned)snap->rx_err,
                           (unsigned)snap->last_rx_status);
        }
        tr->last_rx_err = snap->rx_err;
    }
}

static void render_report_screen(const PocDiagReport *rep,
                                 const UnrecPortSnapshot *unrec,
                                 const UsbdMidiSnapshot *snap,
                                 const MidiUiLog *midi_log,
                                 uint32_t hold_pct) {
    char line[320];

    xsdk_text_draw(40, 18, 1u, 0xFF7CE8FFu,
                   "usbmidi-360  Live USB-MIDI 1.0 Monitor (Bulk IN)");

    if (rep->ver_ok) {
        snprintf(line, sizeof(line),
                 "Kernel: %u.%u.%u.%u (17559:%s) | UsbdSecPatch(745): %s | BE SelfTest: %s",
                 (unsigned)rep->ver.major,
                 (unsigned)rep->ver.minor,
                 (unsigned)rep->ver.build,
                 (unsigned)rep->ver.qfe,
                 rep->build_is_17559 ? "YES" : "NO",
                 rep->auth_read_ok ? (rep->usbd_sec_patched ? "PATCHED" : "UNPATCHED") : "N/A",
                 rep->selftest_ok ? "PASS" : "FAIL");
    } else {
        snprintf(line, sizeof(line),
                 "Kernel: FAIL (rc=0x%08X) | BE SelfTest: %s",
                 (unsigned)rep->kernel_rc,
                 rep->selftest_ok ? "PASS" : "FAIL");
    }
    xsdk_text_draw(40, 44, 1u,
                   (rep->build_is_17559 && rep->usbd_sec_patched && rep->selftest_ok)
                       ? 0xFF8CFF9Eu
                       : 0xFFFFD166u,
                   line);

    snprintf(line, sizeof(line),
             "  SelfTest: %.72s | UnrecPorts(0x%08X): %u/%u",
             rep->selftest_detail,
             (unsigned)POC_USBD_UNREC_TABLE_ADDR,
             (unsigned)unrec->nonzero_count,
             (unsigned)POC_USBD_UNREC_ENTRIES);
    xsdk_text_draw(40, 66, 1u, 0xFFB8F5C8u, line);

    snprintf(line, sizeof(line),
             "DRV: REG=%s ORD=%u/%u | MATCH=%u/%u (last %04X:%04X IF=%02X/%02X) | ADD=%u REM=%u",
             snap->driver_registered ? "YES" : "NO",
             (unsigned)snap->ordinals_resolved,
             (unsigned)snap->ordinals_total,
             (unsigned)snap->match_calls,
             (unsigned)snap->match_hits,
             (unsigned)snap->last_match_vid,
             (unsigned)snap->last_match_pid,
             (unsigned)snap->last_match_if_class,
             (unsigned)snap->last_match_if_subclass,
             (unsigned)snap->add_calls,
             (unsigned)snap->rem_calls);
    xsdk_text_draw(40, 94, 1u,
                   snap->driver_registered ? 0xFF7CE8FFu : 0xFFFF7A7Au,
                   line);

    snprintf(line, sizeof(line),
             "  CONNECTED=%s | EP0=0x%08X | SET_CFG=%s(0x%08X) | EP_IN=0x%08X | INFLIGHT=%s",
             snap->connected ? "YES" : "NO",
             (unsigned)snap->ep0_open_status,
             snap->set_cfg_done ? "OK" : "--",
             (unsigned)snap->set_cfg_status,
             (unsigned)snap->ep_in_open_status,
             snap->bulk_in_inflight ? "YES" : "NO");
    xsdk_text_draw(40, 116, 1u,
                   snap->connected ? 0xFF8CFF9Eu : 0xFFE6EEF8u,
                   line);

    snprintf(line, sizeof(line),
             "  UNREC PORTS (0x%08X): poll #%u active=%u  (unplug & replug MIDI keyboard to enumerate)",
             (unsigned)POC_USBD_UNREC_TABLE_ADDR,
             (unsigned)unrec->poll_seq,
             (unsigned)unrec->nonzero_count);
    xsdk_text_draw(40, 138, 1u, 0xFF9FB4CCu, line);

    if (!snap->dev_desc_valid) {
        xsdk_text_draw(40, 166, 1u, 0xFFFFD166u,
                       "DESC: (waiting for USB-MIDI attach... unplug & replug MIDI keyboard to enumerate)");
        xsdk_text_draw(40, 188, 1u, 0xFF9FB4CCu,
                       "  EP: --");
    } else {
        const UsbMidiConfigInfo *c = &snap->cfg_info;
        snprintf(line, sizeof(line),
                 "DESC: VID:PID=%04X:%04X | bMaxPower=%umA%s | Cfg=%u IF=%u/%u | EmbInJacks=%u",
                 (unsigned)snap->vid,
                 (unsigned)snap->pid,
                 (unsigned)c->max_power_ma,
                 c->exceeds_500ma ? " (>500mA!)" : "",
                 (unsigned)c->config_value,
                 (unsigned)c->interface_number,
                 (unsigned)c->alt_setting,
                 (unsigned)c->num_emb_in_jacks);
        xsdk_text_draw(40, 166, 1u, c->found ? 0xFF8CFF9Eu : 0xFFFFD166u, line);

        if (snap->cfg_desc_valid) {
            snprintf(line, sizeof(line),
                     "  EP: BulkIN=0x%02X MPS=%u | BulkOUT=0x%02X MPS=%u | CfgLen=%uB (parse=%s)",
                     (unsigned)c->bulk_in_ep,
                     (unsigned)c->bulk_in_mps,
                     (unsigned)c->bulk_out_ep,
                     (unsigned)c->bulk_out_mps,
                     (unsigned)snap->cfg_desc_total_len,
                     snap->cfg_parse_ok ? "OK" : "FAIL");
        } else {
            snprintf(line, sizeof(line), "  EP: (no valid Configuration Descriptor)");
        }
        xsdk_text_draw(40, 188, 1u, 0xFFE6EEF8u, line);
    }

    snprintf(line, sizeof(line),
             "BULK IN: rx_ok=%u  rx_err=%u  last_st=0x%08X  last_len=%u  events=%u  drop=%u",
             (unsigned)snap->rx_ok,
             (unsigned)snap->rx_err,
             (unsigned)snap->last_rx_status,
             (unsigned)snap->last_rx_transferred,
             (unsigned)snap->events_total,
             (unsigned)snap->events_dropped);
    xsdk_text_draw(40, 216, 1u,
                   (snap->rx_ok > 0u) ? 0xFF7CE8FFu : 0xFFE6EEF8u,
                   line);

    if (snap->raw_seq == 0u) {
        xsdk_text_draw(40, 238, 1u, 0xFF9FB4CCu,
                       "  Last Raw (non-zero): (none yet - press keys or move controls on MIDI device)");
    } else {
        char hexbuf[64];
        size_t pos = 0u;
        uint32_t show_n = (snap->last_raw_len < 16u) ? snap->last_raw_len : 16u;
        hexbuf[0] = '\0';
        for (uint32_t i = 0u; i < show_n && pos + 4u < sizeof(hexbuf); ++i) {
            int w = snprintf(&hexbuf[pos], sizeof(hexbuf) - pos,
                             (i == 0u) ? "%02X" : " %02X",
                             (unsigned)snap->last_raw[i]);
            if (w > 0) {
                pos += (size_t)w;
            }
        }
        snprintf(line, sizeof(line),
                 "  Last Raw (non-zero, len=%3u): %s",
                 (unsigned)snap->last_raw_len,
                 hexbuf);
        xsdk_text_draw(40, 238, 1u, 0xFFFFE082u, line);
    }

    snprintf(line, sizeof(line),
             "LIVE MIDI EVENTS (last %u, total=%u):",
             (unsigned)midi_log->count,
             (unsigned)midi_log->total_logged_ui);
    xsdk_text_draw(40, 268, 1u, 0xFF7CE8FFu, line);

    if (midi_log->count == 0u) {
        xsdk_text_draw(40, 294, 1u, 0xFF9FB4CCu,
                       "  (no MIDI events decoded yet)");
    } else {
        for (uint32_t i = 0u; i < midi_log->count && i < POC_MIDI_LOG_LINES; ++i) {
            xsdk_text_draw(40, 294 + (int32_t)i * 26, 1u,
                           midi_log->lines[i].color,
                           midi_log->lines[i].text);
        }
    }

    const char *log_p = xsdk_log_path();
    snprintf(line, sizeof(line), "Log: %.105s", (log_p != NULL) ? log_p : "(unavailable)");
    xsdk_text_draw(40, 626, 1u, 0xFF9FB4CCu, line);

    if (hold_pct > 0u) {
        snprintf(line, sizeof(line),
                 "UNPLUG & REPLUG MIDI KEYBOARD TO ENUMERATE | [B] Clean Unlink & Exit to Aurora (BACK: %u%%)",
                 (unsigned)hold_pct);
    } else {
        snprintf(line, sizeof(line),
                 "UNPLUG & REPLUG MIDI KEYBOARD TO ENUMERATE | [B] Clean Unlink & Exit to Aurora");
    }
    xsdk_text_draw(40, 656, 1u, 0xFFFFFFFFu, line);
}

static InputAction poll_input_actions(bool *first_poll,
                                      uint16_t *prev_buttons,
                                      bool *back_held,
                                      uint64_t *back_held_since_us) {
    InputAction act = { false, 0u };
    uint16_t cur = 0u;
    for (int port = 0; port < POC_INPUT_PORTS; ++port) {
        INPUT_STATE st;
        memset(&st, 0, sizeof(st));
        if (XamInputGetState((uint32_t)port, 0u, &st) == ERROR_SUCCESS) {
            cur = (uint16_t)(cur | st.gamepad.buttons);
        }
    }

    if (*first_poll) {
        *first_poll = false;
        *prev_buttons = cur;
        return act;
    }

    const uint16_t pressed = (uint16_t)(cur & (uint16_t)(~(*prev_buttons)));
    *prev_buttons = cur;

    if ((pressed & INPUT_GAMEPAD_B) != 0u) {
        act.exit_requested = true;
        return act;
    }

    const uint64_t now = poc_monotonic_us();
    if ((cur & INPUT_GAMEPAD_BACK) != 0u) {
        if (!(*back_held)) {
            *back_held = true;
            *back_held_since_us = now;
        }
        const uint64_t elapsed = (now >= *back_held_since_us) ? (now - *back_held_since_us) : 0u;
        if (elapsed >= POC_BACK_HOLD_US) {
            act.hold_pct = 100u;
            act.exit_requested = true;
            return act;
        }
        act.hold_pct = (uint32_t)((elapsed * 100ULL) / POC_BACK_HOLD_US);
    } else {
        *back_held = false;
        *back_held_since_us = 0u;
    }

    return act;
}

static void try_launch_aurora_if_present(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        return;
    }
    xsdk_log_write("usbmidi-360: launching Aurora at %s", path);
    int rc = xsdk_launch(path, NULL, 0u);
    xsdk_log_write("usbmidi-360: xsdk_launch(%s) failed (%d)", path, rc);
}

static void quit_to_aurora(void) {
    for (size_t i = 0u; i < sizeof(k_aurora_paths) / sizeof(k_aurora_paths[0]); ++i) {
        try_launch_aurora_if_present(k_aurora_paths[i]);
    }
    for (size_t i = 0u; i < sizeof(k_aurora_paths) / sizeof(k_aurora_paths[0]); ++i) {
        xsdk_log_write("usbmidi-360: fallback launch %s", k_aurora_paths[i]);
        (void)xsdk_launch(k_aurora_paths[i], NULL, 0u);
    }
    xsdk_log_write("usbmidi-360: Aurora not found, returning cleanly");
    xsdk_log_close();
}

int main(void) {
    clock_gettime(CLOCK_MONOTONIC, &g_boot_ts);

    PocDiagReport report;
    UnrecPortSnapshot unrec;
    run_diagnostics(&report, &unrec);

    bool driver_init_ok = false;
    if (report.kernel_ok && report.build_is_17559) {
        driver_init_ok = usbd_midi_init((void *)(uintptr_t)report.kernel_handle, report.build_is_17559);
        xsdk_log_write("usbmidi-360: usbd_midi_init -> %s",
                       driver_init_ok ? "OK (UsbdClassDriver registered)" : "FAIL");
    } else {
        xsdk_log_write("usbmidi-360: usbd_midi_init SKIPPED (kernel_ok=%d build_17559=%d)",
                       report.kernel_ok ? 1 : 0, report.build_is_17559 ? 1 : 0);
    }

    bool gpu_open = false;
    bool present_open = false;
    bool text_open = false;
    uint32_t disp_w = 1280u;
    uint32_t disp_h = 720u;

    if (NT_SUCCESS(xsdk_gpu_open())) {
        gpu_open = true;
        if (NT_SUCCESS(xsdk_present_open(XSDK_DISPLAY_720P, POC_DISPLAY_BUFFERS, POC_SWAP_INTERVAL,
                                         &disp_w, &disp_h))) {
            present_open = true;
            if (NT_SUCCESS(xsdk_text_open())) {
                text_open = true;
            }
        }
    }
    (void)xsdk_system_ui_open();

    if (!gpu_open || !present_open || !text_open) {
        xsdk_log_write("usbmidi-360: graphics/text init incomplete (gpu=%d present=%d text=%d), running input loop",
                       gpu_open ? 1 : 0, present_open ? 1 : 0, text_open ? 1 : 0);
    }

    bool first_poll = true;
    uint16_t prev_buttons = 0u;
    bool back_held = false;
    uint64_t back_held_since_us = 0u;

    uint64_t last_unrec_poll_us = poc_monotonic_us();
    uint32_t prev_unrec_count = unrec.nonzero_count;

    UsbdMidiSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    MidiUiLog midi_log;
    memset(&midi_log, 0, sizeof(midi_log));
    MilestoneTracker tracker;
    memset(&tracker, 0, sizeof(tracker));

    for (;;) {
        const InputAction act =
            poll_input_actions(&first_poll, &prev_buttons, &back_held, &back_held_since_us);
        if (act.exit_requested) {
            xsdk_log_write("usbmidi-360: exit requested");
            break;
        }

        const uint64_t now_us = poc_monotonic_us();
        if (report.build_is_17559) {
            if (now_us >= last_unrec_poll_us &&
                (now_us - last_unrec_poll_us) >= POC_UNREC_POLL_US) {
                last_unrec_poll_us = now_us;
                poll_unrecognized_ports_ro(&report, &unrec);
                if (unrec.nonzero_count != prev_unrec_count) {
                    log_unrec_ports_snapshot(&unrec, false, prev_unrec_count);
                    prev_unrec_count = unrec.nonzero_count;
                }
            }
        }

        if (driver_init_ok) {
            usbd_midi_get_snapshot(&snap);
            log_driver_milestones(&snap, &tracker);

            UsbMidiEvent ev;
            while (usbd_midi_pop_event(&ev)) {
                push_midi_ui_log(&midi_log, &ev);
            }
        }

        if (present_open && text_open) {
            uint32_t front_addr = 0u;
            if (NT_SUCCESS(xsdk_present_begin(&front_addr, POC_BEGIN_TIMEOUT_MS))) {
                const bool ui_open = xsdk_system_ui_open();
                xsdk_gpu_set_target(disp_w, disp_h);
                if (!ui_open) {
                    render_report_screen(&report, &unrec, &snap, &midi_log, act.hold_pct);
                }
                xsdk_gpu_resolve(front_addr, disp_w, disp_h, 0xFF0B1320u);
                xsdk_present_end();
                const uint32_t fence = xsdk_gpu_fence();
                (void)xsdk_gpu_wait(fence, POC_FENCE_TIMEOUT_MS);
            } else {
                (void)xsdk_thread_sleep(16u);
            }
        } else {
            (void)xsdk_thread_sleep(16u);
        }
    }

    if (driver_init_ok) {
        xsdk_log_write("usbmidi-360: shutting down USBD MIDI driver...");
        usbd_midi_shutdown();
        const uint64_t deadline = poc_monotonic_us() + POC_SHUTDOWN_TIMEOUT_US;
        while (!usbd_midi_is_cleanup_done() && poc_monotonic_us() < deadline) {
            (void)xsdk_thread_sleep(10u);
        }
        xsdk_log_write("usbmidi-360: USBD MIDI shutdown done=%d",
                       usbd_midi_is_cleanup_done() ? 1 : 0);
    }

    if (text_open) {
        xsdk_text_close();
    }
    if (present_open) {
        xsdk_present_close();
    }
    if (gpu_open) {
        (void)xsdk_gpu_close();
    }

    quit_to_aurora();
    return 0;
}
