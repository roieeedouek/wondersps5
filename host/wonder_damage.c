/* (Wonder, Switch 2 main ec47e6f8) The Cheats tab's Yoshi & Nabbit damage, in the game. The lifted code calls these
   (nx2/oot_patches.py, patch_wonder_player_damage); what to do with a hit is host/wonder_damage.h's. Nothing is written
   to the save: the state is here, per player, and gone with the process.

   The game's layout used here: a damage component's actor at +0x10; its health at +0x38 (s16); the pending hit's cost at
   +0x90 (s16), reaction +0x9c, death type +0xa0, table switch +0xa8. An actor's components at +0x210 (count +0x208):
   PlayerComponent 0x24, damage reaction 0x2b. PlayerComponent: player number +0xc8, character type +0xd0. The player
   manager ([global]+0x50) keeps a death flag per player number at +0xf68, two bytes each.

   A power-up reaches a player as a message from the item: the sender is the item actor's id (+0x388), and the
   message's byte +0x59 is the item's IsEnableItemStock. An item's AI node leads to its context ([[node+8]+8]), which has
   the actor's name at +0x138 (the actor itself does not) and the actor at +0x1f0. The
   player's two receivers of it write the reserve only when that byte is set. So they are where it heals: the pickup that
   heals has the byte cleared first. */
#include "hos.h"
#include "wonder_damage.h"
#include "../gpu/vk/vk_api.h"   /* (HOS_OPT_WONDER_PLAYER_DAMAGE) */
#include <windows.h>
#include <string.h>

int rx_option(int id, int otherwise);
int hos_wonder_online_now(void);   /* (host/nn_vi.c) */
extern volatile uint64_t hos_step_info_addr;   /* (host/mkw_glue.c: the frame's step) */

static SRWLOCK wd_lock = SRWLOCK_INIT;
static WdPlayer wd_players[WD_PLAYERS];
static volatile int wd_dirty;   /* (some state may be left: clear it when the cheat goes off) */

static int wd_mode(void) {
    /* (never while online play is active, whatever the menu holds) */
    const int mode = hos_wonder_online_now() ? WD_OFF : rx_option(HOS_OPT_WONDER_PLAYER_DAMAGE, WD_OFF);
    if (mode == WD_ONE_HIT || wd_multi(mode)) return mode;
    if (wd_dirty) {
        AcquireSRWLockExclusive(&wd_lock);
        memset(wd_players, 0, sizeof wd_players);
        wd_dirty = 0;
        ReleaseSRWLockExclusive(&wd_lock);
    }
    return WD_OFF;
}

/* The Yoshi or Nabbit this damage component belongs to: its player number, or -1 */
static int wd_owner(Ctx *c, uint64_t component, int *who, uint32_t *skin) {
    const uint64_t actor = component ? recomp_load64(c, component + 0x10) : 0;
    const uint64_t list = actor ? recomp_load64(c, actor + 0x210) : 0;
    if (!list || recomp_load32(c, actor + 0x208) <= 0x2b || recomp_load64(c, list + 0x2b * 8) != component) return -1;
    const uint64_t player = recomp_load64(c, list + 0x24 * 8);
    if (!player) return -1;
    const uint32_t number = (uint32_t)recomp_load32(c, player + 0xc8);
    *skin = (uint32_t)recomp_load32(c, player + 0xd0);
    *who = wd_character(*skin);
    return number < WD_PLAYERS && *who ? (int)number : -1;
}

static float wd_step(Ctx *c) {
    const uint64_t at = hos_step_info_addr;
    const uint32_t bits = at ? (uint32_t)recomp_load32(c, at) : 0;
    float step = 1.0f;
    if (bits) memcpy(&step, &bits, 4);
    return step > 0.0f && step <= 4.0f ? step : 1.0f;
}

void hos_wonder_damage_tick(Ctx *c, uint64_t component, uint64_t manager_global) {
    const int mode = wd_mode();
    int who, n;
    uint32_t skin;
    if (mode == WD_OFF || (n = wd_owner(c, component, &who, &skin)) < 0) return;
    const uint64_t holder = recomp_load64(c, manager_global);
    const uint64_t manager = holder ? recomp_load64(c, holder + 0x50) : 0;
    const int dead = manager ? (int)recomp_load8(c, manager + 0xf68 + 2 * (uint64_t)n) & 1 : 0;
    const int health = (int16_t)recomp_load16(c, component + 0x38);
    AcquireSRWLockExclusive(&wd_lock);
    const int was_hurt = wd_players[n].hurt;
    if (wd_tick(&wd_players[n], mode, component, dead, health, wd_step(c)) && was_hurt)
        hos_log("damage: player %d died: full again", n + 1);
    wd_players[n].skin = skin;
    wd_players[n].seen_ns = health > 0 ? (uint64_t)hos_now_ns() : 0;
    wd_dirty = 1;
    ReleaseSRWLockExclusive(&wd_lock);
}

void hos_wonder_damage_hit(Ctx *c, uint64_t component) {
    const int mode = wd_mode();
    int who, n;
    uint32_t skin;
    if (mode == WD_OFF || (n = wd_owner(c, component, &who, &skin)) < 0) return;
    WdHit hit = {(int16_t)recomp_load16(c, component + 0x90), (int)recomp_load32(c, component + 0x9c),
                 (int)recomp_load32(c, component + 0xa0), (int)recomp_load32(c, component + 0xa8)};
    const WdHit was = hit;
    const int health = (int16_t)recomp_load16(c, component + 0x38);
    AcquireSRWLockExclusive(&wd_lock);
    /* The immediate hit path can be the first callback on a replacement component. */
    wd_bind(&wd_players[n], component);
    const WdResult result = wd_hit(&wd_players[n], mode, who, health, &hit);
    const int hits_lost = wd_players[n].hurt;
    wd_players[n].skin = skin;
    wd_players[n].seen_ns = health > 0 && result != WD_KILL ? (uint64_t)hos_now_ns() : 0;
    wd_dirty = 1;
    ReleaseSRWLockExclusive(&wd_lock);
    if (result != WD_UNTOUCHED) {
        recomp_store16(c, component + 0x90, (uint16_t)hit.damage);
        recomp_store32(c, component + 0x9c, (uint32_t)hit.reaction);
        recomp_store32(c, component + 0xa0, (uint32_t)hit.death);
        recomp_store32(c, component + 0xa8, (uint32_t)hit.transition);
    }
    /* (every hit the game applies to them, counted or not: a test run's log tells which kinds arrive. An empty request,
       cost 0 and no reaction, is not one) */
    static volatile LONG said;
    if (result != WD_SWALLOWED && (was.damage > 0 || was.reaction > WD_IGNORE) && InterlockedIncrement(&said) <= 400)
        hos_log("damage: player %d (%s) cost %d reaction %d death %d table %d health %d, mode %d, skin %u, hits lost %d: %s", n + 1,
                who == WD_YOSHI ? "Yoshi" : "Nabbit", was.damage, was.reaction, was.death, was.transition, health, mode, skin, hits_lost,
                result == WD_KILL ? "lethal" : result == WD_HURT ? "hurt" : "the game's");
}

void hos_wonder_damage_reset(Ctx *c, uint64_t component) {
    (void)c;
    if (!wd_dirty) return;
    AcquireSRWLockExclusive(&wd_lock);
    for (int n = 0; n < WD_PLAYERS; n++)
        if (wd_players[n].component == component) wd_clear(&wd_players[n]);
    ReleaseSRWLockExclusive(&wd_lock);
}

/* The renderer only decorates exact gameplay albedos. They can be shared by players of the same colour, so do not
   decorate that shared texture when a healthy local player also uses it. Old slots expire when their actor stops updating. */
uint32_t hos_wonder_bandages(void) {
    const int mode = wd_mode();
    if (!wd_multi(mode) || !wd_dirty) return 0;
    const uint64_t now = (uint64_t)hos_now_ns();
    uint32_t injured = 0, clear = 0;
    AcquireSRWLockExclusive(&wd_lock);
    for (unsigned i = 0; i < WD_PLAYERS; ++i) {
        const WdPlayer *p = &wd_players[i];
        if (p->skin < 7 || p->skin > 11 || !p->seen_ns || now - p->seen_ns > 1000000000ULL) continue;
        const uint32_t bit = 1u << (p->skin - 7);
        if (p->hurt && p->mode == mode) injured |= bit;
        else clear |= bit;
    }
    ReleaseSRWLockExclusive(&wd_lock);
    return injured & ~clear;
}

/* The standard power-ups' actors (the Koopa fights' copies included). Not the Super Star or the 1-Up. */
static int wd_power_up(const char *name) {
    if (!strcmp(name, "ItemKinoko") || !strcmp(name, "ItemKinokoKoopaJr")) return WD_MUSHROOM;
    static const char *const names[] = {"ItemFireFlower", "ItemElephantSuit",
                                        "ItemElephantSuitKoopa", "ItemKoopalingsElephantSuit", "ItemDrillSuit",
                                        "ItemAwaFlower", "ItemAwaFlowerKoopa", "ItemFlowerPlayerFlower",
                                        "ItemKoopalingsFlowerPot"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(name, names[i])) return WD_POWER_UP;
    return 0;
}

/* A bubble, which is how the reserve lets an item out, is an actor of its own. What it holds is the form the message
   gives (+0x20): the forms the item nodes give for the same power-ups as the names above (mushroom 1). */
static int wd_bubbled_power_up(const char *name, uint32_t form) {
    if (strcmp(name, "ItemBalloon")) return WD_NO_ITEM;
    if (form == 1) return WD_MUSHROOM;
    return form == 2 || form == 3 || form == 4 || form == 6 || form == 9 ? WD_POWER_UP : WD_NO_ITEM;
}

/* The items that sent that message lately: it holds no name, only who sent it */
enum { WD_SENDS = 32 };
static struct { uint32_t id; char name[40]; } wd_sends[WD_SENDS];
static unsigned wd_next_send;

static uint64_t wd_context(Ctx *c, uint64_t node) {
    const uint64_t ai = node ? recomp_load64(c, node + 8) : 0;
    return ai ? recomp_load64(c, ai + 8) : 0;
}

/* A newly recorded checkpoint pass (SetRetryPointPassInfo).
   Its AI inputs are PlayerNo at +0x20 and PlayerCharaType at +0x28;
   the low two bits on both input pointers are engine tags. */
void hos_wonder_checkpoint(Ctx *c, uint64_t node) {
    const int mode = wd_mode();
    if (!wd_multi(mode) || !node) return;
    const uint64_t player_no = recomp_load64(c, node + 0x20) & ~3ULL;
    const uint64_t char_type = recomp_load64(c, node + 0x28) & ~3ULL;
    if (!player_no || !char_type) return;
    const uint32_t n = (uint32_t)recomp_load32(c, player_no) & 0xff;
    if (n >= WD_PLAYERS || !wd_character((uint32_t)recomp_load32(c, char_type))) return;
    AcquireSRWLockExclusive(&wd_lock);
    const int healed = wd_checkpoint_heal(&wd_players[n], mode);
    if (healed) wd_dirty = 1;
    ReleaseSRWLockExclusive(&wd_lock);
    hos_log("damage: player %u reached a checkpoint: %s", n + 1,
            healed ? "healed" : "no healing");
}

/* An item's node about to send it (both of the nodes that do) */
void hos_wonder_item_send(Ctx *c, uint64_t node) {
    if (!wd_multi(wd_mode())) return;
    const uint64_t context = wd_context(c, node);
    const uint64_t at = context ? recomp_load64(c, context + 0x138) : 0;
    const uint64_t actor = context ? recomp_load64(c, context + 0x1f0) : 0;
    if (!at || !actor) return;
    const uint32_t id = (uint32_t)recomp_load32(c, actor + 0x388);
    AcquireSRWLockExclusive(&wd_lock);
    unsigned i = 0;
    while (i < WD_SENDS && wd_sends[i].id != id) i++;
    if (i == WD_SENDS) i = wd_next_send++ % WD_SENDS;
    wd_sends[i].id = id;
    strncpy(wd_sends[i].name, (const char *)GP(at), sizeof wd_sends[i].name - 1);
    ReleaseSRWLockExclusive(&wd_lock);
}

/* A player's receiver has the message, before it looks at the reserve. A second receiver of the same one finds the player
   already healed by this item and the byte already clear. */
static void wd_receive(Ctx *c, uint64_t actor, uint32_t sender, uint64_t message) {
    const int mode = wd_mode();
    if (!wd_multi(mode) || !actor || !message) return;
    const uint64_t list = recomp_load64(c, actor + 0x210);
    if (!list || recomp_load32(c, actor + 0x208) <= 0x24) return;
    const uint64_t player = recomp_load64(c, list + 0x24 * 8);
    if (!player) return;
    const uint32_t n = (uint32_t)recomp_load32(c, player + 0xc8);
    const int who = wd_character((uint32_t)recomp_load32(c, player + 0xd0));
    if (n >= WD_PLAYERS || !who) return;
    const uint32_t form = (uint32_t)recomp_load32(c, message + 0x20);
    uint8_t stock = (uint8_t)recomp_load8(c, message + 0x59);
    char name[sizeof wd_sends[0].name] = "";
    AcquireSRWLockExclusive(&wd_lock);
    for (unsigned i = 0; i < WD_SENDS; i++)
        if (wd_sends[i].id == sender) memcpy(name, wd_sends[i].name, sizeof name);
    const int was_hurt = wd_players[n].hurt;
    int item = wd_power_up(name);
    if (item == WD_NO_ITEM) item = wd_bubbled_power_up(name, form);
    const int healed = wd_pickup(&wd_players[n], mode, who, item, &stock);
    ReleaseSRWLockExclusive(&wd_lock);
    if (healed) recomp_store8(c, message + 0x59, stock);
    if (was_hurt && name[0])
        hos_log("damage: player %u got %s: %s", n + 1, name, healed ? "healed, not kept in reserve" : "no healing");
}

/* The player's item AI node: its actor is [[[node+8]+8]+0x1f0] */
void hos_wonder_pickup_node(Ctx *c, uint64_t node, uint32_t sender, uint64_t message) {
    if (!wd_multi(wd_mode())) return;
    const uint64_t context = wd_context(c, node);
    wd_receive(c, context ? recomp_load64(c, context + 0x1f0) : 0, sender, message);
}

/* The player state that only stocks what it gets: its actor at +0x10; the envelope's sender at +0, message at +0x10 */
void hos_wonder_pickup_state(Ctx *c, uint64_t state, uint64_t envelope) {
    if (!wd_multi(wd_mode())) return;
    wd_receive(c, recomp_load64(c, state + 0x10), (uint32_t)recomp_load32(c, envelope), recomp_load64(c, envelope + 0x10));
}
