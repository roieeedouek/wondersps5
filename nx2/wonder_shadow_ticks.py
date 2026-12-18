"""Guarded lift patch for Shadow Mario's RecordTrackingPosAndOutput node."""
import re

ADDRESSES = (0x815dde50, 0x815ddea0)
DECL = ("extern uint32_t hos_wonder_actor_ticks(uint64_t, uint32_t, uint32_t, uint32_t);\n"
        "extern void hos_wonder_actor_ticks_reset(uint64_t, uint32_t);\n")
HEAD = 'void f_815dde50(Ctx *__restrict A64_NOESC c) {\n'
RESET = '    hos_wonder_actor_ticks_reset(c->x[0], 0); /* WONDER_SHADOW_TICK_RESET */\n'
CAST = '    c->x[8]=recomp_fp_to_int(c->vreg[0][0]&UINT64_C(0xffffffff),32,32,1,4,c->fpcr,&c->fpsr);\n'
CARRY = ('    c->x[8] = hos_wonder_actor_ticks(c->x[19], 0, (uint32_t)c->vreg[0][0],'
         ' (uint32_t)c->x[8]); /* WONDER_SHADOW_TICK_CARRY */\n')


def patch(s):
    changed = s
    if HEAD in changed and RESET not in changed:
        changed = changed.replace(HEAD, HEAD + RESET, 1)
    m = re.search(r'^void f_815ddea0\(Ctx \*__restrict A64_NOESC c\) \{\n', changed, re.M)
    if m:
        end = changed.find('\nvoid f_', m.end())
        if end < 0:
            end = len(changed)
        body = changed[m.start():end]
        if CARRY not in body:
            if body.count(CAST) != 1 or 'recomp_store32_sp(c,c->x[19] + 72,c->x[8]);' not in body:
                raise ValueError("Shadow Mario's tracking cast no longer matches")
            changed = changed[:m.start()] + body.replace(CAST, CAST + CARRY, 1) + changed[end:]
    if changed != s and DECL not in changed:
        header = '#include "a64.h"\n'
        if changed.count(header) != 1:
            raise ValueError("Missing unique lifted header")
        changed = changed.replace(header, header + DECL, 1)
    return changed
