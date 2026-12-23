// Hover Chain (v5, 1.4.0 candidate: edge-case fixes, NOT yet tested in game), driven by the game's own hover code (names from sholdee/conker-decomp).
//
//  - The hover counter is mv->prop (ActorCtl +0x31; ActorCtl pointer at Actor +0x31C). 1 or 2 = jumping
//    (A in the air starts a hover), 3 and up = hovering. The game ends it when A is up and prop >= 19
//    or at prop >= 62, then sets prop 0, Actor +0x100 = 0x55 and Actor +0x89 (norun) = 0xFF.
//  - Chain: a fresh A press after that puts prop back to 1, so the game starts a real hover itself.
//  - A chained hover keeps steering (norun 0) and keeps Conker's forward speed (the game cuts it to 30%
//    at every hover start).
//  - Animation: every hover starts part way into anim 0xE9 and loops from there, so the wind-up pose is
//    gone. For a short while after letting go, other animations are held back (the tail keeps spinning),
//    and chained hovers carry on at one steady spin speed.
#include "modding.h"
#include "PR/ultratypes.h"
#include "recompconfig.h"

#define PLAYER     ((u8*)0x800CC2D0)
#define PRESSED    (*(volatile s32*)0x800CC288) /* gActorPressedButtons */
#define A_BUTTON   0x8000
#define HOVER_END  0x55
#define MIN_END    0x13
#define HOVER_ANIM 0xE9
#define SPIN_SPEED 3.5f
#define FALL_ANIM  0x38

void func_1505E650(u8* actor, u32 anim, f32 speed, f32 blend, f32 arg4, f32 frame, s32 flag); /* actor_playAnim */

#define U8(o)   (*(u8*)(PLAYER + (o)))
#define U16(o)  (*(u16*)(PLAYER + (o)))
#define F32(o)  (*(f32*)(PLAYER + (o)))
#define SHAD    F32(0x28)   /* height above the floor */
#define SPEED   F32(0x3C)
#define ANIMSP  F32(0x4C)
#define ANIMID  U16(0x84)
#define NORUN   U8(0x89)
#define INWATER U8(0xAD)
#define FLAG    U8(0x100)
#define STUNNED U8(0x104)
#define ENERGY  U8(0x1CA)
#define ANIMPTR (*(u8**)(PLAYER + 0x2D0)) /* AnimInstance: anim +4, frame +8, speed +0x10, numFrames +0x18, start +0x20, blend +0x3C */

static u8 mine;       /* this controls call is for the player */
static u8 pre_prop;
static u8 pre_spinning; /* the tail animation was already playing when this controls call began */
static u8 chaining;   /* the current hover was started by this mod */
static u8 energy_then;
static s32 gap;       /* frames left in which the tail keeps spinning after a hover */
static f32 speed_before;
static u8* held_anim; /* animation state hidden from one actor_playAnim call */

static inline __attribute__((always_inline)) int still_airborne(void) {
    return FLAG == HOVER_END && SHAD > 20.0f && !INWATER && !STUNNED && ENERGY >= energy_then;
}

/* func_1505F298 = actor_updatePlayerControls(Actor *actor, OSContPad *pad) */
RECOMP_HOOK("func_1505F298") void hover_chain_controls(u8* actor, u16* pad) {
    u8* mv = *(u8**)(actor + 0x31C);
    mine = actor == PLAYER && mv;
    if (!mine) return;
    pre_prop = mv[0x31];
    pre_spinning = ANIMID == HOVER_ANIM;
    speed_before = SPEED;
    if (pre_prop >= 3) {
        if (pre_prop < MIN_END && !(*pad & A_BUTTON)) mv[0x31] = MIN_END;
    } else if (pre_prop == 0 && FLAG == HOVER_END && (PRESSED & A_BUTTON) && SHAD > 1.0f && !INWATER && !STUNNED) {
        mv[0x31] = 1;
        NORUN = 0;
        chaining = 1;
    }
}

RECOMP_HOOK_RETURN("func_1505F298") void hover_chain_after(void) {
    if (!mine) return;
    mine = 0;
    u8 prop = (*(u8**)(PLAYER + 0x31C))[0x31];
    u8* anim = ANIMPTR;
    if (prop >= 3) {
        s32 old_gap = gap;
        gap = 0;
        if (!anim || (*(u16*)(anim + 0x04) & 0x7FFF) != HOVER_ANIM) return;
        u32 choice = recomp_get_config_u32("repeat_start"); /* eighths of the animation */
        f32 length = *(f32*)(anim + 0x18);
        if (choice > 7 || length <= 8.0f) return;
        f32 start = (f32)(s32)(length * ((f32)(s32)choice * 0.125f));
        if (pre_prop < 3) {
            int seamless = chaining && old_gap > 0 && pre_spinning;
            if (!seamless) {
                if (choice) *(f32*)(anim + 0x08) = start;
                if (chaining) *(s16*)(anim + 0x3C) = 0; /* no cross-fade from the falling pose */
            }
            if (chaining) SPEED = speed_before;
        }
        *(f32*)(anim + 0x20) = start; /* loop point: never wrap back into the wind-up */
        if (chaining) {
            ANIMSP = SPIN_SPEED;
            *(f32*)(anim + 0x10) = SPIN_SPEED;
        }
        return;
    }
    if (pre_prop >= 3 && FLAG == HOVER_END) { /* a hover just ended in the air */
        u32 length = recomp_get_config_u32("spin_gap"); /* 0 off, 1 short, 2 medium, 3 long */
        gap = length == 1 ? 10 : length == 2 ? 20 : length == 3 ? 35 : 0;
        energy_then = ENERGY;
        if (gap && !still_airborne()) gap = 0;
        if (gap) {
            ANIMSP = SPIN_SPEED;
            if (anim) *(f32*)(anim + 0x10) = SPIN_SPEED;
            NORUN = 0;
        }
    } else if (gap > 0) {
        if (ANIMID != HOVER_ANIM) {
            gap = 0; /* something else took over (state load, game animation) */
        } else if (!still_airborne()) {
            gap = 0;
            /* cancelled close to the floor: play the falling pose that was held back */
            if (FLAG == HOVER_END && SHAD > 1.0f && !INWATER && !STUNNED && ENERGY >= energy_then)
                func_1505E650(PLAYER, FALL_ANIM, 1.0f, 5.0f, 0.0f, 0.0f, 0);
        } else if (--gap == 0) {
            NORUN = 0xFF; /* back to the game's own post-hover fall */
            func_1505E650(PLAYER, FALL_ANIM, 1.0f, 5.0f, 0.0f, 0.0f, 0);
        } else {
            NORUN = 0;
        }
    }
    if (prop == 0 && (SHAD <= 1.0f || FLAG != HOVER_END)) chaining = 0;
}

/* func_1505E650 = actor_playAnim(actor, anim, ...). While the tail should keep spinning, hide the player's
   animation state from this one call, which makes the game skip it. */
RECOMP_HOOK("func_1505E650") void hover_chain_hold(u8* actor, u32 anim) {
    held_anim = 0;
    if (actor != PLAYER || (anim & 0xFFFF) == HOVER_ANIM || ANIMID != HOVER_ANIM) return;
    /* The game starts the falling pose inside the very call that ends a hover, before gap is set. */
    int ending = mine && pre_prop >= 3 && (anim & 0xFFFF) == FALL_ANIM && (*(u8**)(PLAYER + 0x31C))[0x31] == 0 &&
                 FLAG == HOVER_END && SHAD > 20.0f && !INWATER && !STUNNED && recomp_get_config_u32("spin_gap") != 0;
    if (!ending && !(gap > 0 && still_airborne())) return;
    held_anim = ANIMPTR;
    ANIMPTR = 0;
}

RECOMP_HOOK_RETURN("func_1505E650") void hover_chain_release(void) {
    if (held_anim) {
        ANIMPTR = held_anim;
        held_anim = 0;
    }
}
