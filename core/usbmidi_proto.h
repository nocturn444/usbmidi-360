#ifndef USBMIDI_PROTO_H
#define USBMIDI_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* USB descriptor types */
#define USBMIDI_DESC_CONFIGURATION 0x02u
#define USBMIDI_DESC_INTERFACE     0x04u
#define USBMIDI_DESC_ENDPOINT      0x05u
#define USBMIDI_DESC_CS_INTERFACE  0x24u
#define USBMIDI_DESC_CS_ENDPOINT   0x25u

/* USB Audio / MIDI class & subclass codes */
#define USBMIDI_CLASS_AUDIO             0x01u
#define USBMIDI_SUBCLASS_AUDIOCONTROL   0x01u
#define USBMIDI_SUBCLASS_AUDIOSTREAMING 0x02u
#define USBMIDI_SUBCLASS_MIDISTREAMING  0x03u

/* USB endpoint transfer attributes */
#define USBMIDI_EP_ATTR_TYPE_MASK 0x03u
#define USBMIDI_EP_ATTR_BULK      0x02u
#define USBMIDI_EP_DIR_IN_MASK    0x80u

/* Class-specific MS Bulk Data Endpoint subtype (midi10.pdf Table 6-7) */
#define USBMIDI_CS_EP_MS_GENERAL 0x01u

/* USB-MIDI 1.0 Code Index Numbers (CIN) */
#define USBMIDI_CIN_MISC       0x0u
#define USBMIDI_CIN_CABLE_EVT  0x1u
#define USBMIDI_CIN_NOTE_OFF   0x8u
#define USBMIDI_CIN_NOTE_ON    0x9u
#define USBMIDI_CIN_POLY_AT    0xAu
#define USBMIDI_CIN_CC         0xBu
#define USBMIDI_CIN_PROG_CHG   0xCu
#define USBMIDI_CIN_CHAN_AT    0xDu
#define USBMIDI_CIN_PITCH_BEND 0xEu

/*
 * Portable MIDI event layout, ABI-compatible with any Xbox 360 homebrew consumer
 * (16 bytes on both 32-bit PowerPC and 64-bit host targets).
 */
typedef struct {
    uint64_t timestamp_us;
    uint8_t status;
    uint8_t data1;
    uint8_t data2;
    uint8_t cable;
    uint8_t _pad[4];
} UsbMidiEvent;

_Static_assert(sizeof(UsbMidiEvent) == 16u, "UsbMidiEvent must be exactly 16 bytes");
_Static_assert(offsetof(UsbMidiEvent, timestamp_us) == 0u, "Unexpected timestamp_us offset");
_Static_assert(offsetof(UsbMidiEvent, status) == 8u, "Unexpected status offset");
_Static_assert(offsetof(UsbMidiEvent, data1) == 9u, "Unexpected data1 offset");
_Static_assert(offsetof(UsbMidiEvent, data2) == 10u, "Unexpected data2 offset");
_Static_assert(offsetof(UsbMidiEvent, cable) == 11u, "Unexpected cable offset");

typedef struct {
    bool found;
    uint8_t config_value;
    uint16_t max_power_ma;
    bool exceeds_500ma;
    uint8_t interface_number;
    uint8_t alt_setting;
    bool has_bulk_in;
    uint8_t bulk_in_ep;
    uint16_t bulk_in_mps;
    bool has_bulk_out;
    uint8_t bulk_out_ep;
    uint16_t bulk_out_mps;
    uint8_t num_emb_in_jacks;
} UsbMidiConfigInfo;

/* Endian-safe byte-wise Little-Endian 16-bit reader (no unaligned/pointer casts). */
static inline uint16_t usbmidi_read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

/*
 * Parse a USB Configuration Descriptor tree looking for a USB-MIDI Class 1.0
 * MIDIStreaming interface (bInterfaceClass=0x01, bInterfaceSubClass=0x03).
 *
 * Returns true if the configuration descriptor is structurally valid (whether
 * or not a MIDIStreaming interface was found, indicated by out->found).
 * Returns false on NULL arguments or malformed/zero-length/truncated descriptors.
 */
bool usbmidi_parse_config_desc(const uint8_t *buf, size_t len, UsbMidiConfigInfo *out);

/*
 * Decode a single 4-byte USB-MIDI 1.0 event packet into UsbMidiEvent.
 * Filters CIN 0x0/0x1 (padding/cable events) and unsupported CINs.
 * Returns true when an event was decoded into *out.
 */
bool usbmidi_decode_packet(const uint8_t pkt[4], uint64_t timestamp_us, UsbMidiEvent *out);

/*
 * Decode a buffer containing zero or more 4-byte USB-MIDI packets.
 * Trailing bytes fewer than 4 are ignored safely.
 * Returns the number of events written to out_events (up to max_events).
 */
size_t usbmidi_decode_buffer(const uint8_t *buf,
                             size_t len,
                             uint64_t timestamp_us,
                             UsbMidiEvent *out_events,
                             size_t max_events);

#ifdef __cplusplus
}
#endif

#endif /* USBMIDI_PROTO_H */
