# usbmidi-360

Clean-room C17 **USB-MIDI Class 1.0** driver and resident system DLL plugin (`usbmidi_360.xex`, ~28 KB, zero FPU/VMX instructions) for **Xbox 360** (retail kernel `17559`), built entirely with open-source [`xenosworks/xsdk`](https://github.com/xenosworks/xsdk) (no Microsoft SDK, no GPL).

> **Note:** Check your USB device's power draw (`bMaxPower`). Xbox 360 USB ports supply up to 500 mA; controllers near or above 500 mA should use a self-powered USB 2.0 hub.

---

## Hardware Verification

Tested live on **Xbox 360 Slim (Trinity)** running retail kernel `17559` + XeUnshackle (`UsbdSecPatch` active) with an **Arturia KeyLab Essential 88** (`1C75:02CC`, 500 mA, Bulk IN `0x81`, MPS 64):

- **4,300+ live MIDI events** decoded with **`0` drops**
- Full 88-key range (`Note On` / `Note Off`), velocity, Control Change (`CC`), and 14-bit Pitch Bend
- Safe hot-plug, unplug, and title-exit cleanup without hanging or crashing the USBD stack

---

## Compatibility

- **Consoles:** Any Xbox 360 (Fat / Slim Trinity / Corona / Winchester) running **retail kernel `17559`** with **`UsbdSecPatch` active** (built into XeUnshackle and most RGH/JTAG/BadUpdate setups so `UsbdIsDeviceAuthenticated` allows non-Xbox USB devices).
- **MIDI Devices:** Any **class-compliant USB-MIDI 1.0** controller, keyboard, or interface exposing a USB Audio/MIDIStreaming interface (`bInterfaceClass = 0x01`, `bInterfaceSubClass = 0x03`) with a Bulk IN endpoint.

---

## Two Binaries Built

1. **`usbmidi_360.xex`** — Resident system DLL plugin (`BASE 0x91440000`, ~28 KB, `< 64 KB` footprint, compiled with `-msoft-float -mno-altivec`). It registers a native `UsbdClassDriver` with `xboxkrnl.exe`, stays resident across title launches, and streams decoded MIDI events into a lock-free SPSC `UsbMidiSharedState` (`'UMID'`) ring buffer.
2. **`default.xex`** — Standalone 720p diagnostic & live MIDI monitor title (`0x82000000`) that inspects kernel `17559` USBD exports, verifies `UsbdSecPatch`, runs big-endian descriptor/ring self-tests, and displays live Bulk IN MIDI notes, CCs, and pitch bend on screen.

---

## Integration Guide for Homebrew Developers

Your homebrew title does **not** need to touch kernel USBD structures or allocate dynamic memory. Simply include [`core/usbmidi_shared.h`](core/usbmidi_shared.h) (and [`core/usbmidi_proto.h`](core/usbmidi_proto.h)), ensure `usbmidi_360.xex` is loaded, locate the `UMID360M` header in the `0x91440000` module range, and pop `UsbMidiEvent` packets lock-free in your update/audio loop.

### Loading `usbmidi_360.xex`

You can load `usbmidi_360.xex` either via DashLaunch (`launch.ini` plugin entry) or dynamically from your title using a kernel system thread (`ExCreateThread` with system-thread flag `0x02` calling `XexLoadImage(..., 8, 0, &h)`):

```c
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "usbmidi_shared.h"
#include "xsdk/kernel.h"

#define USBMIDI_PLUGIN_BASE 0x91440000u
#define USBMIDI_PLUGIN_SPAN 0x00040000u /* 256 KB window: 0x91440000..0x9147FFFF */
#define USBMIDI_LOC_MAGIC0  0x554D4944u /* 'UMID' */
#define USBMIDI_LOC_MAGIC1  0x3336304Du /* '360M' */

typedef struct {
    _Atomic uint32_t magic0;
    uint32_t magic1;
    uint32_t abi_version;
    uint32_t shm_ptr;
} UsbMidiPluginLocator;

/* Kernel system-thread entry to load usbmidi_360.xex if not already loaded */
typedef NTSTATUS (*PfnXexLoadImage)(const char *name, uint32_t type_info, uint32_t ver, HANDLE *mod);

static uint32_t load_usbmidi_sys_thread(void *arg) {
    (void)arg;
    HANDLE hPlugin = 0u;
    if (XexGetModuleHandle("usbmidi_360.xex", &hPlugin) == 0u && hPlugin != 0u) {
        return 0u;
    }
    HANDLE hKernel = 0u;
    if (XexGetModuleHandle("xboxkrnl.exe", &hKernel) == 0u && hKernel != 0u) {
        void *fn = NULL;
        if (NT_SUCCESS(XexGetProcedureAddress(hKernel, 409u, &fn)) && fn != NULL) {
            PfnXexLoadImage pXexLoadImage = (PfnXexLoadImage)fn;
            (void)pXexLoadImage("\\Device\\Mass0\\usbmidi-360\\usbmidi_360.xex", 8u, 0u, &hPlugin);
        }
    }
    return 0u;
}

void start_usbmidi_plugin_loader(void) {
    HANDLE hPlugin = 0u;
    if (XexGetModuleHandle("usbmidi_360.xex", &hPlugin) == 0u && hPlugin != 0u) {
        return; /* Already loaded (e.g. via launch.ini) */
    }
    HANDLE hThread = 0u;
    uint32_t tid = 0u;
    /* Flag 0x02 = system thread; upper byte selects hardware thread mask (HW thread 2) */
    const uint32_t flags = 0x02u | ((1u << 2) << 24);
    (void)ExCreateThread(&hThread, 0x10000u, &tid, NULL,
                         (void *)load_usbmidi_sys_thread, NULL, flags);
    if (hThread != 0u) {
        NtClose(hThread);
    }
}

UsbMidiSharedState *find_usbmidi_shared_state(void) {
    HANDLE hPlugin = 0u;
    if (XexGetModuleHandle("usbmidi_360.xex", &hPlugin) != 0u || hPlugin == 0u) {
        return NULL;
    }

    const LDR_DATA_TABLE_ENTRY *ldr = (const LDR_DATA_TABLE_ENTRY *)(uintptr_t)hPlugin;
    if (ldr->image_base != USBMIDI_PLUGIN_BASE ||
        ldr->image_size < 0x2000u ||
        ldr->image_size > USBMIDI_PLUGIN_SPAN) {
        return NULL;
    }

    const uintptr_t start = (uintptr_t)ldr->image_base + 0x1000u;
    const uintptr_t end   = (uintptr_t)ldr->image_base + (uintptr_t)ldr->image_size - sizeof(UsbMidiPluginLocator);

    for (uintptr_t addr = start; addr <= end; addr += 4u) {
        const UsbMidiPluginLocator *loc = (const UsbMidiPluginLocator *)addr;
        if (atomic_load_explicit(&loc->magic0, memory_order_acquire) == USBMIDI_LOC_MAGIC0 &&
            loc->magic1 == USBMIDI_LOC_MAGIC1 &&
            loc->abi_version == USBMIDI_SHARED_VERSION &&
            loc->shm_ptr >= ldr->image_base &&
            loc->shm_ptr < (ldr->image_base + ldr->image_size)) {
            UsbMidiSharedState *shm = (UsbMidiSharedState *)(uintptr_t)loc->shm_ptr;
            if (usbmidi_shared_is_valid(shm)) {
                return shm;
            }
        }
    }
    return NULL;
}

/* Example poll inside your main loop (zero malloc, lock-free SPSC) */
void poll_midi_example(void) {
    static UsbMidiSharedState *shm = NULL;
    if (shm == NULL) {
        shm = find_usbmidi_shared_state();
        if (shm == NULL) {
            return;
        }
    }

    UsbMidiEvent ev;
    while (usbmidi_shared_pop(shm, &ev)) {
        uint8_t msg_type = (uint8_t)(ev.status & 0xF0u);
        uint8_t channel  = (uint8_t)(ev.status & 0x0Fu);
        (void)msg_type;
        (void)channel;
        /* Handle Note On (0x90), Note Off (0x80), CC (0xB0), Pitch Bend (0xE0), etc. */
    }
}
```

---

## Build Instructions

### 1. Host Unit Tests (`USBMIDI_TARGET=HOST`)

Runs the clean-room descriptor parser, USB-MIDI packet decoder, and lock-free SPSC ring buffer test suite on Linux/macOS/WSL:

```bash
cmake -S . -B build-host -DUSBMIDI_TARGET=HOST -DCMAKE_BUILD_TYPE=Debug
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

### 2. Xbox 360 Console Build (`USBMIDI_TARGET=CONSOLE`)

Uses [`xenosworks/xsdk`](https://github.com/xenosworks/xsdk) (commit pinned in [`XSDK_VERSION`](XSDK_VERSION)) and builds both `default.xex` and `usbmidi_360.xex`:

```bash
# Automated toolchain + xsdk + console package build (outputs to dist/usbmidi-360)
bash tools/ci/build_console.sh dist/usbmidi-360
```

Or manually with an existing `xsdk` checkout and `powerpc-xsdk-elf` toolchain:

```bash
cmake -S . -B build-360 -G Ninja \
  -DUSBMIDI_TARGET=CONSOLE \
  -DCMAKE_TOOLCHAIN_FILE=<path-to-xsdk>/cmake/xsdk.cmake \
  -DXSDK_TOOLCHAIN=<path-to-xsdk-gcc> \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-360 --target usbmidi_monitor
cmake --build build-360 --target usbmidi_360_xex
```

### 3. Optional FTP Deploy (Aurora)

```bash
python3 tools/deploy/install_ftp.py dist/usbmidi-360 --host <console-ip>
```

---

## Resumen en Español

**usbmidi-360** es un controlador **USB-MIDI Class 1.0** y un plugin DLL residente del sistema (`usbmidi_360.xex`, ~28 KB, sin instrucciones FPU/VMX) escrito en **C17 limpio** bajo licencia **MIT** para **Xbox 360** (kernel retail `17559`), compilado exclusivamente con [`xenosworks/xsdk`](https://github.com/xenosworks/xsdk) (sin SDK de Microsoft ni código GPL).

- **Verificación en hardware real:** Probado en vivo en Xbox 360 Trinity (`17559` + XeUnshackle / `UsbdSecPatch`) con un **Arturia KeyLab Essential 88** (`1C75:02CC`, 500 mA, Bulk IN `0x81`, MPS 64): más de 4.300 eventos MIDI decodificados con `0` pérdidas, rango completo de 88 teclas, velocidad, CC, pitch bend y desconexión/reconexión en caliente segura.
- **Compatibilidad:** Funciona en cualquier Xbox 360 (Fat / Slim Trinity / Corona / Winchester) en kernel `17559` con `UsbdSecPatch` activo y cualquier controlador o teclado USB-MIDI 1.0 estándar (clase `0x01` / subclase `0x03`).
- **Dos binarios generados:**
  1. `usbmidi_360.xex`: plugin residente en `0x91440000` (`< 64 KB`) con buffer circular SPSC lock-free (`'UMID'`) para que cualquier homebrew consuma eventos MIDI sin `malloc`.
  2. `default.xex`: monitor MIDI 720p independiente (`0x82000000`) para diagnóstico en consola.

---

## Credits & License

- Built with [`xenosworks/xsdk`](https://github.com/xenosworks/xsdk)
- Protocol implementation based on the **USB-IF Device Class Definition for MIDI Devices v1.0**
- Released under the [MIT License](LICENSE)
