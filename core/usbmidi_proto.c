#include "usbmidi_proto.h"

static void zero_bytes(void *p, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)p;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = 0u;
    }
}

static void copy_bytes(void *dst, const void *src, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

enum {
    EP_DIR_NONE = 0u,
    EP_DIR_BULK_IN = 1u,
    EP_DIR_BULK_OUT = 2u
};

bool usbmidi_parse_config_desc(const uint8_t *buf, size_t len, UsbMidiConfigInfo *out) {
    if (out != NULL) {
        zero_bytes(out, sizeof(*out));
    }
    if (buf == NULL || out == NULL || len < 9u) {
        return false;
    }

    const uint8_t cfg_len = buf[0];
    const uint8_t cfg_type = buf[1];
    if (cfg_len < 9u || cfg_type != USBMIDI_DESC_CONFIGURATION || (size_t)cfg_len > len) {
        return false;
    }

    const uint16_t total_len_u16 = usbmidi_read_u16_le(&buf[2]);
    const size_t total_len = (size_t)total_len_u16;
    if (total_len < (size_t)cfg_len || total_len > len) {
        return false;
    }

    UsbMidiConfigInfo info;
    zero_bytes(&info, sizeof(info));
    info.config_value = buf[5];
    info.max_power_ma = (uint16_t)((uint16_t)buf[8] * 2u);
    info.exceeds_500ma = (info.max_power_ma > 500u);

    bool in_midi_iface = false;
    uint8_t last_ep_dir = EP_DIR_NONE;
    size_t offset = (size_t)cfg_len;

    while (offset < total_len) {
        if (offset + 2u > total_len) {
            return false;
        }

        const uint8_t dlen = buf[offset];
        const uint8_t dtype = buf[offset + 1u];
        if (dlen < 2u || offset + (size_t)dlen > total_len) {
            return false;
        }

        const uint8_t *d = &buf[offset];

        if (!in_midi_iface) {
            if (dtype == USBMIDI_DESC_INTERFACE) {
                if (dlen < 9u) {
                    return false;
                }
                const uint8_t iface_class = d[5];
                const uint8_t iface_subclass = d[6];
                if (iface_class == USBMIDI_CLASS_AUDIO &&
                    iface_subclass == USBMIDI_SUBCLASS_MIDISTREAMING) {
                    in_midi_iface = true;
                    info.found = true;
                    info.interface_number = d[2];
                    info.alt_setting = d[3];
                    last_ep_dir = EP_DIR_NONE;
                }
            }
        } else {
            if (dtype == USBMIDI_DESC_INTERFACE) {
                /* Reached next interface descriptor; stop cleanly. */
                break;
            } else if (dtype == USBMIDI_DESC_ENDPOINT) {
                if (dlen < 7u) {
                    return false;
                }
                const uint8_t ep_addr = d[2];
                const uint8_t bm_attr = d[3];
                const uint16_t mps = usbmidi_read_u16_le(&d[4]);

                if ((bm_attr & USBMIDI_EP_ATTR_TYPE_MASK) == USBMIDI_EP_ATTR_BULK) {
                    if ((ep_addr & USBMIDI_EP_DIR_IN_MASK) != 0u) {
                        if (!info.has_bulk_in) {
                            info.has_bulk_in = true;
                            info.bulk_in_ep = ep_addr;
                            info.bulk_in_mps = mps;
                        }
                        last_ep_dir = EP_DIR_BULK_IN;
                    } else {
                        if (!info.has_bulk_out) {
                            info.has_bulk_out = true;
                            info.bulk_out_ep = ep_addr;
                            info.bulk_out_mps = mps;
                        }
                        last_ep_dir = EP_DIR_BULK_OUT;
                    }
                } else {
                    last_ep_dir = EP_DIR_NONE;
                }
            } else if (dtype == USBMIDI_DESC_CS_ENDPOINT) {
                if (dlen >= 4u && d[2] == USBMIDI_CS_EP_MS_GENERAL) {
                    if (last_ep_dir == EP_DIR_BULK_IN && info.num_emb_in_jacks == 0u) {
                        info.num_emb_in_jacks = d[3];
                    }
                }
            }
        }

        offset += (size_t)dlen;
    }

    copy_bytes(out, &info, sizeof(*out));
    return true;
}

bool usbmidi_decode_packet(const uint8_t pkt[4], uint64_t timestamp_us, UsbMidiEvent *out) {
    if (pkt == NULL || out == NULL) {
        return false;
    }

    const uint8_t cable = (uint8_t)((pkt[0] >> 4u) & 0x0Fu);
    const uint8_t cin = (uint8_t)(pkt[0] & 0x0Fu);

    switch (cin) {
    case USBMIDI_CIN_MISC:
    case USBMIDI_CIN_CABLE_EVT:
        return false;

    case USBMIDI_CIN_NOTE_OFF:
    case USBMIDI_CIN_NOTE_ON:
    case USBMIDI_CIN_POLY_AT:
    case USBMIDI_CIN_CC:
    case USBMIDI_CIN_PITCH_BEND:
        out->timestamp_us = timestamp_us;
        out->status = pkt[1];
        out->data1 = pkt[2];
        out->data2 = pkt[3];
        out->cable = cable;
        out->_pad[0] = 0u;
        out->_pad[1] = 0u;
        out->_pad[2] = 0u;
        out->_pad[3] = 0u;
        return true;

    case USBMIDI_CIN_PROG_CHG:
    case USBMIDI_CIN_CHAN_AT:
        out->timestamp_us = timestamp_us;
        out->status = pkt[1];
        out->data1 = pkt[2];
        out->data2 = 0u;
        out->cable = cable;
        out->_pad[0] = 0u;
        out->_pad[1] = 0u;
        out->_pad[2] = 0u;
        out->_pad[3] = 0u;
        return true;

    default:
        return false;
    }
}

size_t usbmidi_decode_buffer(const uint8_t *buf,
                             size_t len,
                             uint64_t timestamp_us,
                             UsbMidiEvent *out_events,
                             size_t max_events) {
    if (buf == NULL || out_events == NULL || max_events == 0u || len < 4u) {
        return 0u;
    }

    size_t count = 0u;
    size_t offset = 0u;

    while (offset + 4u <= len && count < max_events) {
        if (usbmidi_decode_packet(&buf[offset], timestamp_us, &out_events[count])) {
            count++;
        }
        offset += 4u;
    }

    return count;
}
