#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

#include "usbd_midi_360.h"
#include "xsdk/kernel.h"
#include "xsdk/plugin.h"

typedef struct {
    _Atomic uint32_t magic0;  /* 0x554D4944u 'UMID' set AFTER init */
    uint32_t magic1;          /* 0x3336304Du '360M' */
    uint32_t abi_version;     /* 1u */
    uint32_t shm_ptr;         /* (uint32_t)(uintptr_t)&g_midi_shm */
} UsbMidiPluginLocator;

__attribute__((used))
static UsbMidiPluginLocator g_usbmidi_locator = {
    .magic0 = 0x554D4930u, /* sentinel 'UMI0' in .data until ready */
    .magic1 = 0x3336304Du, /* '360M' */
    .abi_version = 1u,
    .shm_ptr = 0u
};

void plugin_main(HANDLE module) {
    (void)module;

    xsdk_plugin_log_open("\\Device\\Mass0\\usbmidi-360\\usbmidi_plugin.log");
    xsdk_plugin_log("usbmidi_360: plugin_main starting (base 0x91440000)");

    HANDLE hKernel = 0u;
    uint32_t mod_rc = XexGetModuleHandle("xboxkrnl.exe", &hKernel);
    if (mod_rc != 0u || hKernel == 0u) {
        xsdk_plugin_log("usbmidi_360: XexGetModuleHandle(\"xboxkrnl.exe\") failed rc=0x%08X",
                        (unsigned)mod_rc);
        return;
    }

    bool ok = usbd_midi_init((void *)(uintptr_t)hKernel, true);
    if (!ok) {
        xsdk_plugin_log("usbmidi_360: usbd_midi_init failed (requires kernel 17559)");
        return;
    }

    g_usbmidi_locator.shm_ptr = (uint32_t)(uintptr_t)usbd_midi_get_shared_state();
    atomic_store_explicit(&g_usbmidi_locator.magic0, 0x554D4944u, memory_order_release);

    xsdk_plugin_log("usbmidi_360: USBD MIDI class driver active, shm=0x%08X",
                    (unsigned)g_usbmidi_locator.shm_ptr);

    bool prev_connected = false;
    uint16_t prev_vid = 0u;
    uint16_t prev_pid = 0u;

    for (;;) {
        UsbdMidiSnapshot snap;
        usbd_midi_get_snapshot(&snap);

        if (snap.connected != prev_connected ||
            snap.vid != prev_vid ||
            snap.pid != prev_pid) {
            prev_connected = snap.connected;
            prev_vid = snap.vid;
            prev_pid = snap.pid;
            xsdk_plugin_log("usbmidi_360: state connected=%u VID:PID=%04X:%04X rx_ok=%u events=%u",
                            snap.connected ? 1u : 0u,
                            (unsigned)snap.vid,
                            (unsigned)snap.pid,
                            (unsigned)snap.rx_ok,
                            (unsigned)snap.events_total);
        }

        int64_t interval = -5000000LL;
        (void)KeDelayExecutionThread(0u, 0u, &interval);
    }
}
