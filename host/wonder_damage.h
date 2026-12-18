/* (Wonder) The Cheats tab's Yoshi & Nabbit damage: the decisions, apart from the guest (host/wonder_damage.c), so
   tests/test_wonder_damage.py runs them. A hit is what the game's damage component is about to apply: its cost in health,
   its reaction (the game's ReactionType, by index), its death type and the reaction table it switches to (-1: none). */
#ifndef WONDER_DAMAGE_H
#define WONDER_DAMAGE_H
#include <stdint.h>

enum { WD_OFF, WD_ONE_HIT, WD_TWO_HITS, WD_THREE_HITS };
enum { WD_NO_ITEM, WD_MUSHROOM, WD_POWER_UP };
enum { WD_NOBODY, WD_YOSHI, WD_NABBIT };
/* ReactionType's indices in the Switch 2 main module's own hash table */
enum { WD_IGNORE = 1, WD_ONLY_EFFECT = 3, WD_KNOCKBACK_SMALL = 16, WD_SHRINK = 24, WD_ELECTRIC = 30 };
enum { WD_PLAYERS = 12 };   /* (the game's PlayerNo) */
#define WD_RECOVERY 120.0f  /* the invulnerability after each nonlethal hit, in 60 Hz frames of game time */

typedef struct { uint64_t component; float recovery; int hurt, was_dead, mode; uint64_t seen_ns; uint32_t skin; } WdPlayer;
typedef struct { int damage, reaction, death, transition; } WdHit;
typedef enum { WD_UNTOUCHED, WD_SWALLOWED, WD_HURT, WD_KILL } WdResult;

/* the character types 8..11 are the four Yoshis, 7 is Nabbit */
static inline int wd_character(uint32_t type) {
    return (type & ~3u) == 8u ? WD_YOSHI : type == 7u ? WD_NABBIT : WD_NOBODY;
}

/* Small knockback is a real hit for both characters, with or without a reaction-table change.
   Nabbit also gets an effect-only reaction from some enemy hits. */
static inline int wd_qualifies(int who, const WdHit *hit) {
    if (hit->damage > 0) return 0;   /* (it costs health already: an instant-death hazard stays the game's) */
    if (hit->reaction == WD_SHRINK || hit->reaction == WD_ELECTRIC) return 1;
    if (hit->reaction == WD_KNOCKBACK_SMALL) return who == WD_YOSHI || who == WD_NABBIT;
    return who == WD_NABBIT && hit->reaction == WD_ONLY_EFFECT;
}

static inline void wd_heal(WdPlayer *p) { p->hurt = 0; }
static inline void wd_clear(WdPlayer *p) { p->hurt = 0; p->recovery = 0; }
static inline int wd_multi(int mode) { return mode == WD_TWO_HITS || mode == WD_THREE_HITS; }
static inline void wd_select_mode(WdPlayer *p, int mode) {
    if (p->mode && p->mode != mode) wd_clear(p);
    p->mode = mode;
}

static inline int wd_restore(WdPlayer *p, int mode, int item) {
    if (!wd_multi(mode)) return 0;
    wd_select_mode(p, mode);
    if (!p->hurt || item == WD_NO_ITEM) return 0;
    if (mode == WD_THREE_HITS && item == WD_MUSHROOM) {
        // Like Small -> Super: a mushroom cannot supply the powered-up third hit.
        if (p->hurt < 2) return 0;
        p->hurt = 1;
    } else wd_heal(p);
    return 1;
}

/* A newly activated flag restores one hit, independently of the mushroom's
   cap in three-hit mode. Never consume an item or change invulnerability. */
static inline int wd_checkpoint_heal(WdPlayer *p, int mode) {
    if (!wd_multi(mode)) return 0;
    wd_select_mode(p, mode);
    if (!p->hurt) return 0;
    --p->hurt;
    return 1;
}

/* A player got an item. item: regular mushroom or full power-up (wonder_damage.c's list). stock: the "may go to the item
   reserve" flag of the message that gives it. A pickup that heals is used up, so it goes to no reserve; any other keeps
   the game's flag. Returns 1 when it healed. */
static inline int wd_pickup(WdPlayer *p, int mode, int who, int item, uint8_t *stock) {
    if (who == WD_NOBODY || !wd_restore(p, mode, item)) return 0;
    *stock = 0;
    return 1;
}

/* A new component starts fresh. The manager's death flag belongs to the slot, not the component. */
static inline void wd_bind(WdPlayer *p, uint64_t component) {
    if (p->component == component) return;
    wd_clear(p);
    p->component = component;
}

/* Once per update of a player's damage component. dead: the game's death flag for this player. step: 60 Hz frames.
   A still-set flag from a death we already handled must not clear a fresh hit after a same-level respawn. */
static inline int wd_tick(WdPlayer *p, int mode, uint64_t component, int dead, int health, float step) {
    wd_bind(p, component);
    const int died = health <= 0 || (dead && !p->was_dead);
    p->was_dead = dead;
    wd_select_mode(p, mode);
    if (died || !wd_multi(mode)) wd_clear(p);
    if (p->recovery > 0 && step > 0) p->recovery = p->recovery > step ? p->recovery - step : 0;
    return died;
}

/* Before the game applies a hit; may rewrite it */
static inline WdResult wd_hit(WdPlayer *p, int mode, int who, int health, WdHit *hit) {
    if (mode == WD_OFF || who == WD_NOBODY || health <= 0) return WD_UNTOUCHED;
    wd_select_mode(p, mode);
    if (hit->damage >= health) { wd_clear(p); return WD_UNTOUCHED; }
    if (!wd_qualifies(who, hit)) return WD_UNTOUCHED;
    if (wd_multi(mode) && p->recovery > 0) {
        hit->damage = 0, hit->reaction = WD_IGNORE, hit->death = -1, hit->transition = -1;
        return WD_SWALLOWED;
    }
    if (mode == WD_ONE_HIT || p->hurt >= mode - 1) {
        wd_clear(p);
        hit->damage = health;
        return WD_KILL;
    }
    ++p->hurt;
    p->recovery = WD_RECOVERY;
    /* (Nabbit gets Yoshi's knockback. Not his table switch: Nabbit's tables are in another order) */
    if (who == WD_NABBIT) hit->reaction = WD_KNOCKBACK_SMALL;
    return WD_HURT;
}
#endif
