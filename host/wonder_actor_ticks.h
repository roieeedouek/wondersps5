/* (Wonder) Whole 60-Hz ticks for actor actions with an integer-only history
   or counter. Keep a remainder per action instance, reset on native entry,
   and never invent an update while the game is paused. The caller locks. */
#pragma once
#include <stdint.h>

enum { WONDER_ACTOR_KINDS = 4, WONDER_ACTOR_SLOTS = 128 };
typedef struct {
    uint64_t node, used;
    double remainder;
} WonderActorTickSlot;

typedef struct {
    WonderActorTickSlot slots[WONDER_ACTOR_KINDS][WONDER_ACTOR_SLOTS];
    uint64_t serial;
} WonderActorTicks;

static inline void wonder_actor_ticks_reset(WonderActorTicks *s, uint64_t node, uint32_t kind) {
    if (!node || kind >= WONDER_ACTOR_KINDS) return;
    WonderActorTickSlot *row = s->slots[kind];
    for (int i = 0; i < WONDER_ACTOR_SLOTS; ++i) {
        if (row[i].node == node) { row[i] = (WonderActorTickSlot){0}; return; }
    }
}

static inline uint32_t wonder_actor_ticks(WonderActorTicks *s, uint64_t node, uint32_t kind,
                                          float amount, uint32_t stock, int timed) {
    if (!node || kind >= WONDER_ACTOR_KINDS) return stock;
    if (!timed || !(amount >= 0.0f && amount < 1.0f)) {
        wonder_actor_ticks_reset(s, node, kind);
        return stock;
    }
    if (amount == 0.0f) return 0;
    WonderActorTickSlot *row = s->slots[kind], *slot = &row[0];
    for (int i = 0; i < WONDER_ACTOR_SLOTS; ++i) {
        if (row[i].node == node) { slot = &row[i]; break; }
        if (row[i].used < slot->used) slot = &row[i];
    }
    if (slot->node != node) *slot = (WonderActorTickSlot){.node = node};
    slot->used = ++s->serial;
    double sum = slot->remainder + (double)amount;
    /* One tick at most. Snap the float error of a step such as 60/137 at
       the integer boundary; never carry a negative fraction forward. */
    if (sum >= 1.0 - 0.000002) {
        slot->remainder = sum > 1.0 ? sum - 1.0 : 0.0;
        return 1;
    }
    slot->remainder = sum;
    return 0;
}
