// Air meter: draws the user's hand-drawn snorkel tank (Conker style) while the player is underwater,
// in place of the vanilla bloodshot head, which is hidden by patching its draw and its bubbles.
// The game counts breath in the player object (word at +0xB0, low half): it ticks up while submerged,
// resets on surfacing, and at 0x619 the player loses health. The tank shows 1 - counter/0x619:
// it starts black (full of air) and water rises from the bottom as the breath is used; the red eyes
// fade in with the water level; bubbles drift up inside the water and above the snorkel.
// Drawn by patching func_15096934, the last display-list step of the HUD chain (it only appends a
// call to the end-of-frame list), then adding our own commands after it. Every layer is a textured
// rectangle using RT64's extended texture rectangle (coordinates past the 4:3 frame). Each layer is a
// 32x64 placeholder texture that the HD Icons pack replaces with the real drawing by hash.

#include "modding.h"
#include "PR/ultratypes.h"
#define F3DEX_GBI_2
#define _SHIFTL(v, s, w) ((u32)(((u32)(v) & ((0x01 << (w)) - 1)) << (s)))
#define _SHIFTR(v, s, w) ((u32)(((u32)(v) >> (s)) & ((0x01 << (w)) - 1)))
#include "PR/gbi.h"
#include "recomputils.h"

#define W(a) (*(volatile u32*)(a))
#define PLAYER 0x800CC2D0
#define AIR_MAX 0x619

enum { L_BASE, L_BLACK, L_BLUE, L_IB1, L_IB2, L_IB3, L_IB4, L_OB1, L_OB2, L_OB3, L_EYES };

// Layers are placed with the design's own 1920x1080 pixel positions. Game screen units are 10.2 fixed
// point: x centre (146 units) is pixel 960 at 4.86 pixels per unit, y is 5 pixels per unit.
#define QX(px) ((((s32)(px) - 960) * 400) / 486 + 584)
#define QY(py) (((s32)(py) * 4) / 5)

// Water window on the canvas (the blue layer's box).
#define WIN_TOP 379
#define WIN_BOT 662

// The RDP reads texture memory from RDRAM, and the mod's own data is not in RDRAM, so the placeholder
// textures are copied to the top 4 MB of RAM, which the game never uses (its last used block is at
// 0x803FF000). A loaded save state zeroes that area, so it is checked every frame.
#define TEXBASE 0x807F0000

static const s8 sin64[64] = {0, 10, 20, 29, 38, 47, 56, 63, 71, 77, 83, 88, 92, 96, 98, 100,
                             100, 100, 98, 96, 92, 88, 83, 77, 71, 63, 56, 47, 38, 29, 20, 10,
                             0, -10, -20, -29, -38, -47, -56, -63, -71, -77, -83, -88, -92, -96, -98, -100,
                             -100, -100, -98, -96, -92, -88, -83, -77, -71, -63, -56, -47, -38, -29, -20, -10};

static u32 frames;

static inline __attribute__((always_inline)) Gfx *put(Gfx *g, u32 w0, u32 w1) {
    g->words.w0 = w0;
    g->words.w1 = w1;
    return g + 1;
}

static inline __attribute__((always_inline)) void copy_tex(u32 dst, const u16 *tex) {
    const u32 *src = (const u32 *)tex;
    u32 i;
    if (W(dst) == src[0] && W(dst + 0xFFC) == src[1023] && W(dst + 0x800) == src[512]) {
        return;
    }
    for (i = 0; i < 1024; i++) {
        W(dst + i * 4) = src[i];
    }
}

#include "air_meter_tex.h"

// Draws layer i with its top-left at (x0, y0) design pixels, tinted white at alpha a, showing only
// the rows between design y cy0 and cy1.
static inline __attribute__((always_inline)) Gfx *draw(Gfx *g, s32 i, s32 x0, s32 y0, s32 cy0, s32 cy1, u32 a) {
    s32 qx0 = QX(x0), qx1 = qx0 + layer_qw[i], qy0 = QY(y0), qy1 = qy0 + layer_qh[i];
    s32 yt = qy0, yb = qy1;
    u32 t;
    if (a == 0) {
        return g;
    }
    if (yt < QY(cy0)) {
        yt = QY(cy0);
    }
    if (yb > QY(cy1)) {
        yb = QY(cy1);
    }
    if (yb <= yt) {
        return g;
    }
    // texture row offset (10.5) = rows skipped * dtdy / 128; no runtime divides (the mod compiler
    // turns those into trap instructions the recompiler cannot translate)
    t = (u32)(((yt - qy0) * layer_dtdy[i]) >> 7) & 0xFFFF;
    gDPLoadTextureBlock(g++, TEXBASE + i * 0x1000, G_IM_FMT_RGBA, G_IM_SIZ_16b, 32, 64, 0,
                        G_TX_CLAMP | G_TX_NOMIRROR, G_TX_CLAMP | G_TX_NOMIRROR, 5, 6, G_TX_NOLOD, G_TX_NOLOD);
    gDPSetPrimColor(g++, 0, 0, 255, 255, 255, a);
    g = put(g, (0x64 << 24) | 0x000002, 0 | (0x800 << 3) | (0x800 << 15));
    g = put(g, ((u32)(qx0 & 0xFFFF) << 16) | (u32)(yt & 0xFFFF), ((u32)(qx1 & 0xFFFF) << 16) | (u32)(yb & 0xFFFF));
    g = put(g, (0 << 16) | t, ((u32)layer_dsdx[i] << 16) | layer_dtdy[i]);
    return g;
}

// Fade in at the start of a bubble's life and out at the end; p is its progress, 0..255.
static inline __attribute__((always_inline)) u32 ramp(u32 p) {
    if (p < 24) {
        return (p * 255) / 24;
    }
    if (p > 200) {
        return ((256 - p) * 255) / 56;
    }
    return 255;
}

// Bubbles inside the water: rate (65536 / frames per rise), phase, sway cycles per rise, sway width (px).
static const u16 ib_rate[4] = {780, 585, 676, 520};
static const u8 ib_phase[4] = {0, 70, 140, 200};
static const u8 ib_cyc[4] = {2, 3, 2, 3};
static const u8 ib_amp[4] = {9, 7, 6, 8};
// Bubbles over the snorkel.
static const u16 ob_rate[3] = {437, 555, 493};
static const u8 ob_phase[3] = {20, 130, 210};
static const u8 ob_cyc[3] = {2, 2, 3};
static const u8 ob_amp[3] = {7, 6, 5};

RECOMP_PATCH Gfx *func_15096934(Gfx *g) {
    u32 water, air, w, h, fill, p;
    s32 i, wl, x, y, bw, bh, top, bot;

    g->words.w0 = 0xDE000000;
    g->words.w1 = 0x80087408;
    g++;
    *(volatile u8*)0x800D2DAB = 0;

    frames++;
    water = (W(PLAYER + 0xAC) >> 16) & 0xFF;
    air = W(PLAYER + 0xB0) & 0xFFFF;
    if (!water || air == 0) {
        return g;
    }
    w = W(0x800BE620);
    h = W(0x800BE624);
    if (w < 64 || w > 2000 || h < 64 || h > 2000) {
        w = 292;
        h = 216;
    }
    if (air > AIR_MAX) {
        air = AIR_MAX;
    }
    fill = (air * 1000) / AIR_MAX;
    copy_all();
    wl = WIN_BOT - ((WIN_BOT - WIN_TOP) * (s32)fill) / 1000;

    g = put(g, (0xE0 << 24) | 0x525464, (0x1 << 28) | 0x64);
    gDPPipeSync(g++);
    gDPSetScissor(g++, G_SC_NON_INTERLACE, 0, 0, w, h);
    gDPSetCycleType(g++, G_CYC_1CYCLE);
    gDPSetTexturePersp(g++, G_TP_NONE);
    gDPSetTextureFilter(g++, G_TF_BILERP);
    gDPSetTextureLUT(g++, G_TT_NONE);
    gDPSetAlphaCompare(g++, G_AC_NONE);
    gDPSetRenderMode(g++, G_RM_XLU_SURF, G_RM_XLU_SURF2);
    gDPSetCombineLERP(g++, TEXEL0, 0, PRIMITIVE, 0, TEXEL0, 0, PRIMITIVE, 0,
                      TEXEL0, 0, PRIMITIVE, 0, TEXEL0, 0, PRIMITIVE, 0);

    // Black air, with the blue water below the line.
    g = draw(g, L_BLACK, layer_box[L_BLACK][0], layer_box[L_BLACK][1], 0, 1080, 255);
    g = draw(g, L_BLUE, layer_box[L_BLUE][0], layer_box[L_BLUE][1], wl, WIN_BOT, 255);

    // Bubbles rising through the water, each swaying on its own cycle.
    for (i = 0; i < 4; i++) {
        bw = layer_box[L_IB1 + i][2] - layer_box[L_IB1 + i][0];
        bh = layer_box[L_IB1 + i][3] - layer_box[L_IB1 + i][1];
        top = wl + bh / 2;
        bot = WIN_BOT - bh / 2 - 6;
        if (bot - top < 24) {
            continue;
        }
        p = (((frames * ib_rate[i]) >> 8) + ib_phase[i]) & 255;
        x = (layer_box[L_IB1 + i][0] + layer_box[L_IB1 + i][2]) / 2
            + (ib_amp[i] * sin64[(p * ib_cyc[i] / 4 + ib_phase[i]) & 63]) / 100 - bw / 2;
        y = bot - ((bot - top) * (s32)p) / 256 - bh / 2;
        g = draw(g, L_IB1 + i, x, y, wl, WIN_BOT, ramp(p));
    }

    g = draw(g, L_BASE, layer_box[L_BASE][0], layer_box[L_BASE][1], 0, 1080, 255);

    // Red eyes fade in with the water level: 50% used is 50% opaque, empty is solid.
    g = draw(g, L_EYES, layer_box[L_EYES][0], layer_box[L_EYES][1], 0, 1080, (fill * 255) / 1000);

    // Bubbles drifting up and away from the snorkel.
    for (i = 0; i < 3; i++) {
        p = (((frames * ob_rate[i]) >> 8) + ob_phase[i]) & 255;
        x = layer_box[L_OB1 + i][0] + (ob_amp[i] * sin64[(p * ob_cyc[i] / 4 + ob_phase[i]) & 63]) / 100 + ((s32)p * 12) / 256;
        y = layer_box[L_OB1 + i][1] + 22 - ((s32)p * 62) / 256;
        g = draw(g, L_OB1 + i, x, y, 0, 1080, ramp(p));
    }
    return g;
}



// The vanilla bloodshot head and its rising bubbles are replaced by the tank. The game draws the head
// only while its alpha byte (D_800D24C8 + 0xBA) is nonzero, and draws bubble slots (D_800D2460, 16
// bytes each, state byte at +0xD) only in state 1 or 2, so both are cleared right after the game's
// own updates run. (Patching their draw functions crashed the game at startup.)
RECOMP_HOOK_RETURN("func_1509093C") void hide_head(void) {
    *(volatile u8*)0x800D2582 = 0;
}

RECOMP_HOOK_RETURN("func_1508F9F4") void hide_head_bubbles(void) {
    u32 k;
    for (k = 0; k < 6; k++) {
        *(volatile u8*)(0x800D246D + k * 16) = 0;
    }
}
