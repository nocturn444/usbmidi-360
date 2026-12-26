#ifndef USBMIDI_SHARED_H
#define USBMIDI_SHARED_H

#include "usbmidi_proto.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USBMIDI_SHARED_MAGIC   0x554D4944u /* 'UMID' */
#define USBMIDI_SHARED_VERSION 1u
#define USBMIDI_RING_CAPACITY  256u

_Static_assert((USBMIDI_RING_CAPACITY >= 2u) &&
                   ((USBMIDI_RING_CAPACITY & (USBMIDI_RING_CAPACITY - 1u)) == 0u),
               "USBMIDI_RING_CAPACITY must be a power of 2 >= 2");

/*
 * Versioned lock-free Single-Producer Single-Consumer (SPSC) shared contract
 * for resident plugin integration between usbmidi_360.xex (producer) and any
 * Xbox 360 homebrew consumer.
 *
 * Uses C11/C17 <stdatomic.h> acquire/release memory ordering (lwsync/sync on
 * PowerPC GCC 15) with zero dynamic memory allocation.
 */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t event_size;
    uint32_t capacity;
    _Atomic uint32_t device_connected;
    uint16_t vid;
    uint16_t pid;
    uint16_t max_power_ma;
    uint16_t _reserved;
    _Atomic uint32_t packets_rx;
    _Atomic uint32_t events_dropped;
    _Atomic uint32_t head;
    _Atomic uint32_t tail;
    UsbMidiEvent events[USBMIDI_RING_CAPACITY];
} UsbMidiSharedState;

_Static_assert(offsetof(UsbMidiSharedState, events) == 40u,
               "UsbMidiSharedState.events must stay 8-byte aligned at offset 40");

static inline void usbmidi_shared_init(UsbMidiSharedState *s) {
    if (s == NULL) {
        return;
    }

    s->magic = USBMIDI_SHARED_MAGIC;
    s->version = USBMIDI_SHARED_VERSION;
    s->event_size = (uint16_t)sizeof(UsbMidiEvent);
    s->capacity = USBMIDI_RING_CAPACITY;
    atomic_init(&s->device_connected, 0u);
    s->vid = 0u;
    s->pid = 0u;
    s->max_power_ma = 0u;
    s->_reserved = 0u;
    atomic_init(&s->packets_rx, 0u);
    atomic_init(&s->events_dropped, 0u);
    atomic_init(&s->head, 0u);
    atomic_init(&s->tail, 0u);

    for (size_t i = 0u; i < USBMIDI_RING_CAPACITY; ++i) {
        s->events[i].timestamp_us = 0u;
        s->events[i].status = 0u;
        s->events[i].data1 = 0u;
        s->events[i].data2 = 0u;
        s->events[i].cable = 0u;
        s->events[i]._pad[0] = 0u;
        s->events[i]._pad[1] = 0u;
        s->events[i]._pad[2] = 0u;
        s->events[i]._pad[3] = 0u;
    }
}

static inline bool usbmidi_shared_is_valid(const UsbMidiSharedState *s) {
    return (s != NULL) && (s->magic == USBMIDI_SHARED_MAGIC) &&
           (s->version == USBMIDI_SHARED_VERSION) &&
           (s->event_size == (uint16_t)sizeof(UsbMidiEvent)) &&
           (s->capacity == USBMIDI_RING_CAPACITY);
}

static inline size_t usbmidi_shared_count(const UsbMidiSharedState *s) {
    if (s == NULL) {
        return 0u;
    }
    const uint32_t h = atomic_load_explicit(&s->head, memory_order_acquire);
    const uint32_t t = atomic_load_explicit(&s->tail, memory_order_acquire);
    return (size_t)(h - t);
}

/*
 * Producer-only push. Increments events_dropped when the ring is full.
 */
static inline bool usbmidi_shared_push(UsbMidiSharedState *s, const UsbMidiEvent *ev) {
    if (s == NULL || ev == NULL) {
        return false;
    }

    const uint32_t h = atomic_load_explicit(&s->head, memory_order_relaxed);
    const uint32_t t = atomic_load_explicit(&s->tail, memory_order_acquire);
    if ((uint32_t)(h - t) >= USBMIDI_RING_CAPACITY) {
        const uint32_t dropped = atomic_load_explicit(&s->events_dropped, memory_order_relaxed);
        atomic_store_explicit(&s->events_dropped, dropped + 1u, memory_order_relaxed);
        return false;
    }

    s->events[h & (USBMIDI_RING_CAPACITY - 1u)] = *ev;
    atomic_store_explicit(&s->head, h + 1u, memory_order_release);
    return true;
}

/*
 * Consumer-only pop.
 */
static inline bool usbmidi_shared_pop(UsbMidiSharedState *s, UsbMidiEvent *out) {
    if (s == NULL || out == NULL) {
        return false;
    }

    const uint32_t t = atomic_load_explicit(&s->tail, memory_order_relaxed);
    const uint32_t h = atomic_load_explicit(&s->head, memory_order_acquire);
    if (h == t) {
        return false;
    }

    *out = s->events[t & (USBMIDI_RING_CAPACITY - 1u)];
    atomic_store_explicit(&s->tail, t + 1u, memory_order_release);
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* USBMIDI_SHARED_H */
