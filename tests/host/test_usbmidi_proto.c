#include "usbmidi_proto.h"
#include "usbmidi_shared.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,   \
                    #cond);                                                      \
            abort();                                                             \
        }                                                                        \
    } while (0)

static void test_composite_9byte_and_stop_at_next_iface(void) {
    /*
     * Config Descriptor (wTotalLength = 96 = 0x0060, bConfigurationValue = 1, bMaxPower = 50 -> 100 mA)
     * - Interface 0: AudioControl (0x01 / 0x01) + CS_INTERFACE (9 bytes)
     * - Interface 1: AudioStreaming (0x01 / 0x02)
     * - Interface 2: MIDIStreaming (0x01 / 0x03), alt 0
     *   - CS_INTERFACE MS_HEADER (7 bytes)
     *   - 9-byte Bulk IN EP 0x81, MPS = 64 (0x40, 0x00)
     *   - CS_ENDPOINT MS_GENERAL (5 bytes), bNumEmbMIDIJack = 2
     *   - 9-byte Bulk OUT EP 0x02, MPS = 64 (0x40, 0x00)
     *   - CS_ENDPOINT MS_GENERAL (5 bytes), bNumEmbMIDIJack = 1
     * - Interface 3: HID (0x03 / 0x00) + Interrupt IN EP 0x83 (should NOT be parsed)
     */
    const uint8_t desc[] = {
        /* Config descriptor (9) */
        0x09u, 0x02u, 0x60u, 0x00u, 0x04u, 0x01u, 0x00u, 0x80u, 50u,
        /* Interface 0: AudioControl (9) */
        0x09u, 0x04u, 0x00u, 0x00u, 0x00u, 0x01u, 0x01u, 0x00u, 0x00u,
        /* CS_INTERFACE AC Header (9) */
        0x09u, 0x24u, 0x01u, 0x00u, 0x01u, 0x09u, 0x00u, 0x01u, 0x01u,
        /* Interface 1: AudioStreaming (9) */
        0x09u, 0x04u, 0x01u, 0x00u, 0x00u, 0x01u, 0x02u, 0x00u, 0x00u,
        /* Interface 2: MIDIStreaming (9) */
        0x09u, 0x04u, 0x02u, 0x00u, 0x02u, 0x01u, 0x03u, 0x00u, 0x00u,
        /* CS_INTERFACE MS_HEADER (7) */
        0x07u, 0x24u, 0x01u, 0x00u, 0x01u, 0x25u, 0x00u,
        /* 9-byte Bulk IN EP 0x81, MPS=64 */
        0x09u, 0x05u, 0x81u, 0x02u, 0x40u, 0x00u, 0x00u, 0x00u, 0x00u,
        /* CS_ENDPOINT MS_GENERAL (5), bNumEmbMIDIJack=2 */
        0x05u, 0x25u, 0x01u, 0x02u, 0x01u,
        /* 9-byte Bulk OUT EP 0x02, MPS=64 */
        0x09u, 0x05u, 0x02u, 0x02u, 0x40u, 0x00u, 0x00u, 0x00u, 0x00u,
        /* CS_ENDPOINT MS_GENERAL (5), bNumEmbMIDIJack=1 */
        0x05u, 0x25u, 0x01u, 0x01u, 0x03u,
        /* Interface 3: HID (9) */
        0x09u, 0x04u, 0x03u, 0x00u, 0x01u, 0x03u, 0x00u, 0x00u, 0x00u,
        /* 7-byte Interrupt IN EP 0x83, MPS=8 (must be ignored) */
        0x07u, 0x05u, 0x83u, 0x03u, 0x08u, 0x00u, 0x0Au
    };

    CHECK(sizeof(desc) == 96u);

    UsbMidiConfigInfo info;
    CHECK(usbmidi_parse_config_desc(desc, sizeof(desc), &info));
    CHECK(info.found);
    CHECK(info.config_value == 1u);
    CHECK(info.max_power_ma == 100u);
    CHECK(!info.exceeds_500ma);
    CHECK(info.interface_number == 2u);
    CHECK(info.alt_setting == 0u);
    CHECK(info.has_bulk_in);
    CHECK(info.bulk_in_ep == 0x81u);
    CHECK(info.bulk_in_mps == 64u);
    CHECK(info.has_bulk_out);
    CHECK(info.bulk_out_ep == 0x02u);
    CHECK(info.bulk_out_mps == 64u);
    CHECK(info.num_emb_in_jacks == 2u);
}

static void test_7byte_hs_512_and_power_warning(void) {
    /*
     * 7-byte Bulk IN (512 B = 0x0200 LE) + 7-byte Bulk OUT (512 B)
     * bMaxPower = 251 -> 502 mA -> exceeds_500ma == true
     */
    const uint8_t desc_over_500[] = {
        0x09u, 0x02u, 0x20u, 0x00u, 0x01u, 0x02u, 0x00u, 0x80u, 251u,
        0x09u, 0x04u, 0x00u, 0x01u, 0x02u, 0x01u, 0x03u, 0x00u, 0x00u,
        0x07u, 0x05u, 0x82u, 0x02u, 0x00u, 0x02u, 0x00u,
        0x07u, 0x05u, 0x04u, 0x02u, 0x00u, 0x02u, 0x00u
    };

    CHECK(sizeof(desc_over_500) == 32u);

    UsbMidiConfigInfo info;
    CHECK(usbmidi_parse_config_desc(desc_over_500, sizeof(desc_over_500), &info));
    CHECK(info.found);
    CHECK(info.config_value == 2u);
    CHECK(info.max_power_ma == 502u);
    CHECK(info.exceeds_500ma);
    CHECK(info.interface_number == 0u);
    CHECK(info.alt_setting == 1u);
    CHECK(info.has_bulk_in);
    CHECK(info.bulk_in_ep == 0x82u);
    CHECK(info.bulk_in_mps == 512u);
    CHECK(info.has_bulk_out);
    CHECK(info.bulk_out_ep == 0x04u);
    CHECK(info.bulk_out_mps == 512u);
    CHECK(info.num_emb_in_jacks == 0u);

    /* Boundary check: bMaxPower = 250 -> exact 500 mA -> exceeds_500ma == false */
    uint8_t desc_exact_500[sizeof(desc_over_500)];
    memcpy(desc_exact_500, desc_over_500, sizeof(desc_over_500));
    desc_exact_500[8] = 250u;
    CHECK(usbmidi_parse_config_desc(desc_exact_500, sizeof(desc_exact_500), &info));
    CHECK(info.max_power_ma == 500u);
    CHECK(!info.exceeds_500ma);
}

static void test_non_midi_and_malformed_descriptors(void) {
    UsbMidiConfigInfo info;

    /* Valid HID-only descriptor: returns true, found == false */
    const uint8_t hid_only[] = {
        0x09u, 0x02u, 0x19u, 0x00u, 0x01u, 0x01u, 0x00u, 0x80u, 25u,
        0x09u, 0x04u, 0x00u, 0x00u, 0x01u, 0x03u, 0x01u, 0x02u, 0x00u,
        0x07u, 0x05u, 0x81u, 0x03u, 0x08u, 0x00u, 0x0Au
    };
    CHECK(usbmidi_parse_config_desc(hid_only, sizeof(hid_only), &info));
    CHECK(!info.found);
    CHECK(info.config_value == 1u);
    CHECK(info.max_power_ma == 50u);

    /* NULL / too short / wrong descriptor type */
    CHECK(!usbmidi_parse_config_desc(NULL, 9u, &info));
    CHECK(!usbmidi_parse_config_desc(hid_only, sizeof(hid_only), NULL));
    CHECK(!usbmidi_parse_config_desc(hid_only, 8u, &info));

    uint8_t bad_type[9] = {0x09u, 0x01u, 0x09u, 0x00u, 0x00u, 0x01u, 0x00u, 0x80u, 50u};
    CHECK(!usbmidi_parse_config_desc(bad_type, sizeof(bad_type), &info));

    /* Zero-length sub-descriptor */
    const uint8_t zero_len[] = {
        0x09u, 0x02u, 0x0Du, 0x00u, 0x01u, 0x01u, 0x00u, 0x80u, 50u,
        0x00u, 0x04u, 0x00u, 0x00u
    };
    CHECK(!usbmidi_parse_config_desc(zero_len, sizeof(zero_len), &info));
    CHECK(!info.found);

    /* Truncated wTotalLength > buffer len */
    const uint8_t trunc_total[] = {
        0x09u, 0x02u, 0x20u, 0x00u, 0x01u, 0x01u, 0x00u, 0x80u, 50u,
        0x09u, 0x04u, 0x00u, 0x00u, 0x00u, 0x01u, 0x03u, 0x00u, 0x00u
    };
    CHECK(!usbmidi_parse_config_desc(trunc_total, sizeof(trunc_total), &info));
    CHECK(!info.found);

    /* Descriptor bLength extends past wTotalLength */
    const uint8_t trunc_inner[] = {
        0x09u, 0x02u, 0x0Eu, 0x00u, 0x01u, 0x01u, 0x00u, 0x80u, 50u,
        0x09u, 0x04u, 0x00u, 0x00u, 0x00u
    };
    CHECK(!usbmidi_parse_config_desc(trunc_inner, sizeof(trunc_inner), &info));
    CHECK(!info.found);

    /* Truncated endpoint descriptor (< 7 bytes) inside MIDIStreaming */
    const uint8_t trunc_ep[] = {
        0x09u, 0x02u, 0x17u, 0x00u, 0x01u, 0x01u, 0x00u, 0x80u, 50u,
        0x09u, 0x04u, 0x00u, 0x00u, 0x01u, 0x01u, 0x03u, 0x00u, 0x00u,
        0x05u, 0x05u, 0x81u, 0x02u, 0x40u
    };
    CHECK(!usbmidi_parse_config_desc(trunc_ep, sizeof(trunc_ep), &info));
    CHECK(!info.found);
}

static void test_packet_and_buffer_decoding(void) {
    UsbMidiEvent ev;

    /* Padding / reserved CINs must be filtered */
    const uint8_t cin0[4] = {0x00u, 0x00u, 0x00u, 0x00u};
    const uint8_t cin1[4] = {0x21u, 0x90u, 0x3Cu, 0x7Fu};
    const uint8_t cin4[4] = {0x04u, 0xF0u, 0x7Eu, 0x7Fu};
    CHECK(!usbmidi_decode_packet(cin0, 100u, &ev));
    CHECK(!usbmidi_decode_packet(cin1, 100u, &ev));
    CHECK(!usbmidi_decode_packet(cin4, 100u, &ev));
    CHECK(!usbmidi_decode_packet(NULL, 100u, &ev));
    CHECK(!usbmidi_decode_packet(cin0, 100u, NULL));

    /* CIN 0x8: NoteOff on cable 1 */
    const uint8_t note_off[4] = {0x18u, 0x81u, 0x3Cu, 0x40u};
    CHECK(usbmidi_decode_packet(note_off, 1000u, &ev));
    CHECK(ev.timestamp_us == 1000u);
    CHECK(ev.cable == 1u);
    CHECK(ev.status == 0x81u);
    CHECK(ev.data1 == 0x3Cu);
    CHECK(ev.data2 == 0x40u);

    /* CIN 0x9: NoteOn on cable 0 */
    const uint8_t note_on[4] = {0x09u, 0x90u, 0x40u, 0x7Fu};
    CHECK(usbmidi_decode_packet(note_on, 2000u, &ev));
    CHECK(ev.cable == 0u);
    CHECK(ev.status == 0x90u);
    CHECK(ev.data1 == 0x40u);
    CHECK(ev.data2 == 0x7Fu);

    /* CIN 0xA: PolyAT on cable 2 */
    const uint8_t poly_at[4] = {0x2Au, 0xA2u, 0x3Cu, 0x55u};
    CHECK(usbmidi_decode_packet(poly_at, 3000u, &ev));
    CHECK(ev.cable == 2u);
    CHECK(ev.status == 0xA2u);
    CHECK(ev.data1 == 0x3Cu);
    CHECK(ev.data2 == 0x55u);

    /* CIN 0xB: CC on cable 3 */
    const uint8_t cc[4] = {0x3Bu, 0xB3u, 0x01u, 0x64u};
    CHECK(usbmidi_decode_packet(cc, 4000u, &ev));
    CHECK(ev.cable == 3u);
    CHECK(ev.status == 0xB3u);
    CHECK(ev.data1 == 0x01u);
    CHECK(ev.data2 == 0x64u);

    /* CIN 0xC: Program Change (data2 forced to 0) */
    const uint8_t prog_chg[4] = {0x4Cu, 0xC4u, 0x2Au, 0xFFu};
    CHECK(usbmidi_decode_packet(prog_chg, 5000u, &ev));
    CHECK(ev.cable == 4u);
    CHECK(ev.status == 0xC4u);
    CHECK(ev.data1 == 0x2Au);
    CHECK(ev.data2 == 0x00u);

    /* CIN 0xD: Channel Pressure (data2 forced to 0) */
    const uint8_t chan_at[4] = {0x5Du, 0xD5u, 0x63u, 0xAAu};
    CHECK(usbmidi_decode_packet(chan_at, 6000u, &ev));
    CHECK(ev.cable == 5u);
    CHECK(ev.status == 0xD5u);
    CHECK(ev.data1 == 0x63u);
    CHECK(ev.data2 == 0x00u);

    /* CIN 0xE: Pitch Bend */
    const uint8_t pitch_bend[4] = {0x0Eu, 0xE0u, 0x00u, 0x40u};
    CHECK(usbmidi_decode_packet(pitch_bend, 7000u, &ev));
    CHECK(ev.cable == 0u);
    CHECK(ev.status == 0xE0u);
    CHECK(ev.data1 == 0x00u);
    CHECK(ev.data2 == 0x40u);

    /* Buffer decode with padding + trailing incomplete bytes + max_events */
    const uint8_t buf[] = {
        0x00u, 0x00u, 0x00u, 0x00u, /* ignored CIN 0 */
        0x09u, 0x90u, 0x3Cu, 0x7Fu, /* NoteOn */
        0x01u, 0x00u, 0x00u, 0x00u, /* ignored CIN 1 */
        0x1Cu, 0xC1u, 0x05u, 0x99u, /* ProgChg */
        0x0Bu, 0xB0u, 0x07u, 0x64u, /* CC */
        0x09u, 0x90u                /* trailing 2 bytes */
    };

    UsbMidiEvent out[4];
    size_t n = usbmidi_decode_buffer(buf, sizeof(buf), 9999u, out, 4u);
    CHECK(n == 3u);
    CHECK(out[0].status == 0x90u && out[0].data1 == 0x3Cu && out[0].data2 == 0x7Fu);
    CHECK(out[1].status == 0xC1u && out[1].data1 == 0x05u && out[1].data2 == 0x00u && out[1].cable == 1u);
    CHECK(out[2].status == 0xB0u && out[2].data1 == 0x07u && out[2].data2 == 0x64u);

    /* Capped max_events */
    n = usbmidi_decode_buffer(buf, sizeof(buf), 9999u, out, 2u);
    CHECK(n == 2u);
}

static void test_shared_spsc_ring(void) {
    UsbMidiSharedState shm;
    usbmidi_shared_init(&shm);

    CHECK(usbmidi_shared_is_valid(&shm));
    CHECK(shm.magic == USBMIDI_SHARED_MAGIC);
    CHECK(shm.version == USBMIDI_SHARED_VERSION);
    CHECK(shm.event_size == 16u);
    CHECK(shm.capacity == USBMIDI_RING_CAPACITY);
    CHECK(usbmidi_shared_count(&shm) == 0u);
    CHECK(atomic_load(&shm.events_dropped) == 0u);

    UsbMidiEvent ev = {0};
    CHECK(!usbmidi_shared_pop(&shm, &ev));

    /* Fill to full capacity (256) */
    for (uint32_t i = 0u; i < USBMIDI_RING_CAPACITY; ++i) {
        UsbMidiEvent in = {
            .timestamp_us = (uint64_t)i * 100u,
            .status = 0x90u,
            .data1 = (uint8_t)(i & 0x7Fu),
            .data2 = (uint8_t)((i + 1u) & 0x7Fu),
            .cable = (uint8_t)(i & 0x0Fu)
        };
        CHECK(usbmidi_shared_push(&shm, &in));
    }
    CHECK(usbmidi_shared_count(&shm) == USBMIDI_RING_CAPACITY);

    /* Overflow increments events_dropped */
    UsbMidiEvent extra = {.timestamp_us = 1u, .status = 0x80u, .data1 = 60u, .data2 = 0u, .cable = 0u};
    CHECK(!usbmidi_shared_push(&shm, &extra));
    CHECK(!usbmidi_shared_push(&shm, &extra));
    CHECK(atomic_load(&shm.events_dropped) == 2u);

    /* Drain and verify FIFO order */
    for (uint32_t i = 0u; i < USBMIDI_RING_CAPACITY; ++i) {
        CHECK(usbmidi_shared_pop(&shm, &ev));
        CHECK(ev.timestamp_us == (uint64_t)i * 100u);
        CHECK(ev.status == 0x90u);
        CHECK(ev.data1 == (uint8_t)(i & 0x7Fu));
        CHECK(ev.data2 == (uint8_t)((i + 1u) & 0x7Fu));
        CHECK(ev.cable == (uint8_t)(i & 0x0Fu));
    }
    CHECK(usbmidi_shared_count(&shm) == 0u);
    CHECK(!usbmidi_shared_pop(&shm, &ev));

    /* Wraparound across multiple ring cycles and uint32 index rollover */
    atomic_init(&shm.head, UINT32_MAX - 5u);
    atomic_init(&shm.tail, UINT32_MAX - 5u);

    for (uint32_t round = 0u; round < USBMIDI_RING_CAPACITY * 3u; ++round) {
        UsbMidiEvent in = {
            .timestamp_us = 50000ull + round,
            .status = 0xB0u,
            .data1 = (uint8_t)(round & 0x7Fu),
            .data2 = (uint8_t)((round * 3u) & 0x7Fu),
            .cable = 0u
        };
        CHECK(usbmidi_shared_push(&shm, &in));
        CHECK(usbmidi_shared_count(&shm) == 1u);
        CHECK(usbmidi_shared_pop(&shm, &ev));
        CHECK(ev.timestamp_us == in.timestamp_us);
        CHECK(ev.data1 == in.data1);
        CHECK(ev.data2 == in.data2);
        CHECK(usbmidi_shared_count(&shm) == 0u);
    }
}

int main(void) {
    test_composite_9byte_and_stop_at_next_iface();
    test_7byte_hs_512_and_power_warning();
    test_non_midi_and_malformed_descriptors();
    test_packet_and_buffer_decoding();
    test_shared_spsc_ring();
    printf("All usbmidi_proto & usbmidi_shared tests passed.\n");
    return 0;
}
