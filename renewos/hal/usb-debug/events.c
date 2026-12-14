/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) lgreitis and RepriseOS contributors.
 * Adapted for RenewOS from RepriseOS/extensions, extensions/usb-debug. */
#include "events.h"
#include "osos-2.0.5.h"
#include "rv_debug.h"
#include <stddef.h>

#define EVENT_LEASE_US 30000000u

/* EVENT_LOG kinds beyond rv_trace_kind, sampled by the UI timer. */
enum { EVENT_DISK_POWER = 0x100, EVENT_UNDERRUN };

struct event {
    uint32_t time; /* µs */
    uint32_t kind;
    uint32_t argument;
};

/* The UI task writes and the USB task drains. Leave a slot free to tell
 * full from empty. Only a host drain counts as activity, not a tracepoint. */
struct event_ring {
    uint32_t head, tail, slots, dropped, reported;
    uint32_t powered, underruns, last_drain;
    struct event events[];
};

static struct event_ring *volatile events;

static void event_add(uint32_t kind, uint32_t argument)
{
    struct event_ring *r = events;
    if (!r)
        return;
    uint32_t irq = rv_irq_save();
    uint32_t head = r->head, following = head + 1 == r->slots ? 0 : head + 1;
    if (following == r->tail)
        r->dropped++;
    else {
        r->events[head] = (struct event){Clock_GetMicroseconds(), kind, argument};
        r->head = following;
    }
    rv_irq_restore(irq);
}

/* The ATA clock gate, not a claim that a powered disk is spinning. */
static uint32_t disk_powered(void)
{
    return !(*(const volatile uint32_t *)ClockRegister_PowerGate0 & PowerGate0_ATA);
}

static uint32_t underruns(void)
{
    return RV_FIELD(AudioOutputQueue, AudioOutputQueue_underruns, volatile uint32_t);
}

/* UI task, like the tracepoints. Decide expiry and detach in the same
 * critical section as a drain so a concurrent renewal cannot be missed. */
static struct event_ring *live_ring(rv_extension_handle self, int stop)
{
    struct event_ring *r = events;
    if (!r)
        return NULL;
    uint32_t irq = rv_irq_save();
    int expired = stop || Clock_GetMicroseconds() - r->last_drain >= EVENT_LEASE_US;
    if (expired)
        events = NULL;
    rv_irq_restore(irq);
    if (!expired)
        return r;
    rv_trace_probe volatile *slot = rv_debug_trace_slot();
    if (slot && *slot == event_add)
        *slot = NULL;
    rv_free(self, r);
    return NULL;
}

void events_start(rv_extension_handle self, uint16_t entries)
{
    live_ring(self, 1);
    if (!entries)
        return;
    struct event_ring *r = rv_alloc(self, sizeof *r + (entries + 1) * sizeof(struct event));
    if (!r)
        return;
    r->slots = entries + 1;
    r->powered = disk_powered();
    r->underruns = underruns();
    r->last_drain = Clock_GetMicroseconds();
    __asm__ volatile("" ::: "memory");
    events = r;
    rv_trace_probe volatile *slot = rv_debug_trace_slot();
    if (slot)
        *slot = event_add;
}

int events_poll(rv_extension_handle self)
{
    struct event_ring *r = live_ring(self, 0);
    if (!r)
        return 0;
    uint32_t powered = disk_powered(), count = underruns();
    if (powered != r->powered)
        event_add(EVENT_DISK_POWER, r->powered = powered);
    if (count != r->underruns)
        event_add(EVENT_UNDERRUN, r->underruns = count);
    return 1;
}

uint32_t events_drain(uint32_t *reply, uint32_t capacity)
{
    uint32_t irq = rv_irq_save();
    struct event_ring *r = events;
    uint32_t count = 0, dropped = 0;
    if (r) {
        r->last_drain = Clock_GetMicroseconds();
        uint32_t head = r->head;
        count = head >= r->tail ? head - r->tail : r->slots - r->tail + head;
        if (count > (capacity - 8) / sizeof(struct event))
            count = (capacity - 8) / sizeof(struct event);
        dropped = r->dropped - r->reported;
        r->reported += dropped;
        struct event *out = (struct event *)(reply + 2);
        uint32_t tail = r->tail;
        for (uint32_t i = 0; i < count; ++i) {
            out[i] = r->events[tail];
            tail = tail + 1 == r->slots ? 0 : tail + 1;
        }
        r->tail = tail;
    }
    rv_irq_restore(irq);
    reply[0] = count;
    reply[1] = dropped;
    return 8 + count * sizeof(struct event);
}
