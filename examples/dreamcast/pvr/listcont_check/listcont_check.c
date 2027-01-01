/* KallistiOS ##version##

   listcont_check.c
   Copyright (C) 2026 Daniel Fairchild

   Hardware check of TA list continuation: renders scenes in several list
   groups, directly and with vertex DMA, with the same bins in every group
   and with each group's own bins, then reads pixels back from the frame
   buffer and compares them with the colours the groups must leave.

   Cases:
   - one group, as without list continuation;
   - three groups with the opaque, translucent and punch-through lists: depth
     carried from group to group, a translucent group between opaque ones;
   - the same scene where group 0 only has opaque bins, group 1 only
     translucent bins, group 2 opaque and punch-through bins;
   - eight groups, one stripe each;
   - eight groups sent directly, each with an opaque, a translucent and a
     punch-through list, as a renderer that keeps its submission order sends
     them: each group's opaque list is drawn over the translucent list of
     the group before, and the number of groups used changes from frame to
     frame;
   - 300 polygons in one tile in a middle group, with 8-word bins, so the
     tile's list runs into the shared overflow OPBs;
   - modifier volumes in one group and in two: a volume must only act on
     the polygons of its own group;
   - two groups with a sort mode each (pvr_set_group_presort()), changed
     between scenes;
   - some of the above with one vertex buffer
     (pvr_init_params_t::vbuf_doublebuf_disabled).

   Prints one line per checked pixel and "LISTCONT RESULT: PASS" or FAIL.
   Build with -DFSAA=1 to run every case with FSAA, -DFRAMES=n to render n
   frames per case (12 by default).
*/

#include <kos.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef FSAA
#define FSAA 0
#endif

/* Frames rendered per case before the pixels are read */
#ifndef FRAMES
#define FRAMES 12
#endif

KOS_INIT_FLAGS(INIT_DEFAULT);

/* What the PVR driver under test has: 0 = no list groups, 1 =
   pvr_list_continue(), 2 = and pvr_set_group_presort(), 3 = and
   pvr_init_params_t::list_groups. For checking the commits one by one. */
#ifndef LEVEL
#define LEVEL 3
#endif

#if LEVEL < 3
typedef struct { int opb_sizes[5]; } pvr_list_group_params_t;
#endif

#define DMA_BUF_SIZE (256 * 1024)
#define LIST_COUNT 5   /* opaque, opaque modifier, translucent, translucent modifier, punch-through */

static uint8_t dma_buf[LIST_COUNT][DMA_BUF_SIZE] __attribute__((aligned(32)));

/* Set to run the next case with one vertex buffer
   (pvr_init_params_t::vbuf_doublebuf_disabled) */
static int single_vbuf;

static int failures;
static int checks;

enum {
    C_BG = 0x001f, C_RED = 0xf800, C_GREEN = 0x07e0, C_YELLOW = 0xffe0,
    C_CYAN = 0x07ff, C_MAGENTA = 0xf81f, C_WHITE = 0xffff, C_GREY = 0x8410,
    C_BLACK = 0x0000
};

static uint32_t argb_of(uint16_t c) {
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;

    return 0xff000000 | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) |
           (b << 3 | b >> 2);
}

static void quad_cmp(pvr_list_t list, float x0, float y0, float x1, float y1,
                     float z, uint16_t colour, int comparison) {
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    pvr_vertex_t v[4] __attribute__((aligned(32)));
    uint32_t argb = argb_of(colour);
    float sx = FSAA ? 2.0f : 1.0f;
    int i;

    pvr_poly_cxt_col(&cxt, list);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = comparison;
    cxt.depth.write = PVR_DEPTHWRITE_ENABLE;
    pvr_poly_compile(&hdr, &cxt);

    for(i = 0; i < 4; i++) {
        v[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        v[i].x = ((i & 1) ? x1 : x0) * sx;
        v[i].y = (i & 2) ? y1 : y0;
        v[i].z = z;
        v[i].argb = argb;
        v[i].oargb = 0;
    }

    pvr_prim(&hdr, sizeof(hdr));
    pvr_prim(v, sizeof(v));
}

static void quad(pvr_list_t list, float x0, float y0, float x1, float y1,
                 float z, uint16_t colour) {
    quad_cmp(list, x0, y0, x1, y1, z, colour, PVR_DEPTHCMP_GREATER);
}

/* A quad with two colours: `outside`, and `inside` where a modifier volume
   covers it. */
static void quad_mod(pvr_list_t list, float x0, float y0, float x1, float y1,
                     float z, uint16_t outside, uint16_t inside) {
    pvr_poly_cxt_t cxt;
    pvr_poly_mod_hdr_t hdr;
    pvr_vertex_pcm_t v[4] __attribute__((aligned(32)));
    float sx = FSAA ? 2.0f : 1.0f;
    int i;

    pvr_poly_cxt_col_mod(&cxt, list);
    cxt.gen.culling = PVR_CULLING_NONE;
    pvr_poly_mod_compile(&hdr, &cxt);

    for(i = 0; i < 4; i++) {
        v[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        v[i].x = ((i & 1) ? x1 : x0) * sx;
        v[i].y = (i & 2) ? y1 : y0;
        v[i].z = z;
        v[i].argb0 = argb_of(outside);
        v[i].argb1 = argb_of(inside);
        v[i].d1 = v[i].d2 = 0;
    }

    pvr_prim(&hdr, sizeof(hdr));
    pvr_prim(v, sizeof(v));
}

/* A modifier volume over a rectangle of the screen, in front of the quads:
   two triangles, the second one closing the volume. */
static void volume(pvr_list_t list, float x0, float y0, float x1, float y1,
                   float z) {
    pvr_mod_hdr_t hdr;
    pvr_modifier_vol_t m;
    float sx = FSAA ? 2.0f : 1.0f;

    m.flags = PVR_CMD_VERTEX_EOL;
    m.az = m.bz = m.cz = z;
    m.d1 = m.d2 = m.d3 = m.d4 = m.d5 = m.d6 = 0;

    pvr_mod_compile(&hdr, list, PVR_MODIFIER_OTHER_POLY, PVR_CULLING_NONE);
    pvr_prim(&hdr, sizeof(hdr));
    m.ax = x0 * sx;
    m.ay = y1;
    m.bx = x0 * sx;
    m.by = y0;
    m.cx = x1 * sx;
    m.cy = y1;
    pvr_prim(&m, sizeof(m));

    pvr_mod_compile(&hdr, list, PVR_MODIFIER_INCLUDE_LAST_POLY,
                    PVR_CULLING_NONE);
    pvr_prim(&hdr, sizeof(hdr));
    m.ax = x0 * sx;
    m.ay = y0;
    m.bx = x1 * sx;
    m.by = y1;
    m.cx = x1 * sx;
    m.cy = y0;
    pvr_prim(&m, sizeof(m));
}

static void check(const char *name, int x, int y, uint16_t want) {
    /* With FSAA too, the frame buffer is 640 pixels wide: the PVR scales
       the tiles down as it writes them out. */
    uint16_t got = vram_s[y * 640 + x];

    checks++;

    if(got != want)
        failures++;

    printf("LISTCONT %-15s %3d,%3d %04x want %04x %s\n", name, x, y, got,
           want, got == want ? "ok" : "FAIL");
}

/* Start a PVR with `groups` list groups, the given bins (one set for all,
   or one per group), DMA or not. */
static void start(int groups, const pvr_list_group_params_t *per_group,
                  const int bins[LIST_COUNT], int dma) {
    pvr_init_params_t params = {
        .opb_sizes = { bins[0], bins[1], bins[2], bins[3], bins[4] },
        .vertex_buf_size = 512 * 1024,
        .dma_enabled = dma != 0,
        .fsaa_enabled = FSAA,
        .opb_overflow_count = 3,
        .vbuf_doublebuf_disabled = single_vbuf,
#if LEVEL >= 1
        .list_group_count = groups,
#endif
#if LEVEL >= 3
        .list_groups = per_group,
#endif
    };
    int i;

    if(pvr_init(&params) < 0) {
        printf("LISTCONT pvr_init failed\n");
        exit(1);
    }

    pvr_set_bg_color(0.0f, 0.0f, 1.0f);

    if(dma) {
        for(i = 0; i < LIST_COUNT; i++) {
            int used = 0, g;

            for(g = 0; g < groups; g++)
                used |= per_group ? per_group[g].opb_sizes[i] : bins[i];

            /* dma 2: only the opaque list is collected in RAM, the others
               are submitted directly ("hybrid") */
            if(used && (dma == 1 || i == PVR_LIST_OP_POLY))
                pvr_set_vertbuf(i, dma_buf[i], DMA_BUF_SIZE);
        }
    }
}

static void finish(void) {
    if(pvr_wait_ready() < 0) {
        printf("LISTCONT pvr_wait_ready timed out\n");
        failures++;
    }

    pvr_wait_render_done();
    vid_waitvbl();
    vid_waitvbl();
}

#if LEVEL >= 1
/* Three groups: red (opaque), green (translucent, nearer), then yellow
   (opaque, nearest), cyan (opaque, behind the red) and magenta
   (punch-through, nearest). */
static void scene3(void) {
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_OP_POLY);
    quad(PVR_LIST_OP_POLY, 80, 80, 560, 400, 1.0f, C_RED);
    pvr_list_finish();
    pvr_list_continue();
    pvr_list_begin(PVR_LIST_TR_POLY);
    quad(PVR_LIST_TR_POLY, 160, 120, 480, 360, 2.0f, C_GREEN);
    pvr_list_finish();
    pvr_list_continue();
    pvr_list_begin(PVR_LIST_OP_POLY);
    quad(PVR_LIST_OP_POLY, 240, 180, 400, 300, 3.0f, C_YELLOW);
    quad(PVR_LIST_OP_POLY, 500, 120, 540, 360, 0.5f, C_CYAN);
    pvr_list_finish();
    pvr_list_begin(PVR_LIST_PT_POLY);
    quad(PVR_LIST_PT_POLY, 300, 96, 340, 112, 4.0f, C_MAGENTA);
    pvr_list_finish();
    pvr_scene_finish();
}

static void check3(const char *name) {
    check(name, 10, 10, C_BG);
    check(name, 100, 100, C_RED);
    check(name, 200, 150, C_GREEN);
    check(name, 320, 240, C_YELLOW);
    check(name, 520, 240, C_RED);
    check(name, 320, 104, C_MAGENTA);
}

static void case3(int dma, int per_group) {
    static const pvr_list_group_params_t groups[3] = {
        { { PVR_BINSIZE_16, 0, 0, 0, 0 } },
        { { 0, 0, PVR_BINSIZE_16, 0, 0 } },
        { { PVR_BINSIZE_16, 0, 0, 0, PVR_BINSIZE_16 } },
    };
    static const int bins[LIST_COUNT] = {
        PVR_BINSIZE_16, 0, PVR_BINSIZE_16, 0, PVR_BINSIZE_16
    };
    char name[32];
    int f;

    snprintf(name, sizeof(name), "%s3%s%s",
             dma == 2 ? "mixed" : dma ? "dma" : "direct",
             per_group ? "-bins" : "", single_vbuf ? "-1vbuf" : "");
    start(3, per_group ? groups : NULL, bins, dma);

    for(f = 0; f < FRAMES; f++) {
        pvr_wait_ready();
        scene3();
    }

    finish();
    check3(name);
    pvr_shutdown();
}

#endif

#if LEVEL >= 1
static const uint16_t stripe[8] = {
    C_RED, C_GREEN, C_YELLOW, C_CYAN, C_MAGENTA, C_WHITE, C_GREY, C_BLACK
};

/* A quad sent straight to the TA through the store queues (pvr_dr_target(),
   pvr_dr_commit()) */
static void quad_dr(pvr_list_t list, float x0, float y0, float x1, float y1,
                    float z, uint16_t colour) {
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t *hdr;
    pvr_vertex_t *v;
    uint32_t argb = argb_of(colour);
    float sx = FSAA ? 2.0f : 1.0f;
    int i;

    pvr_poly_cxt_col(&cxt, list);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.write = PVR_DEPTHWRITE_ENABLE;

    hdr = pvr_dr_target();
    pvr_poly_compile(hdr, &cxt);
    pvr_dr_commit(hdr);

    for(i = 0; i < 4; i++) {
        v = pvr_dr_target();
        v->flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        v->x = ((i & 1) ? x1 : x0) * sx;
        v->y = (i & 2) ? y1 : y0;
        v->z = z;
        v->argb = argb;
        v->oargb = 0;
        pvr_dr_commit(v);
    }
}

/* No vertex buffers, everything sent to the TA directly, as a renderer that
   must keep the submission order does it: opaque polygons go out as they
   come, translucent and punch-through ones are set aside, and when enough
   are set aside they are sent and the opaque list goes on in the next list
   group. Eight list groups, of which a frame uses `used`.

   Group g draws in column g: an opaque quad, and over it a translucent quad
   at the top and a punch-through quad at the bottom (not in odd groups when
   used < 8). The opaque list of group g + 1 also draws a strip on column g,
   behind all of it but with depth compare "always": it shows only because
   group g + 1 is drawn after group g, translucent list included. */
static void case_flush(int used) {
    static const int bins[LIST_COUNT] = {
        PVR_BINSIZE_16, 0, PVR_BINSIZE_16, 0, PVR_BINSIZE_16
    };
    char name[32];
    int f, g, n, x, pt;

    snprintf(name, sizeof(name), "direct-flush%d", used);
    start(8, NULL, bins, 0);

    for(f = 0; f < FRAMES; f++) {
        /* A different number of groups from frame to frame */
        n = (f < FRAMES - 2 && (f & 1)) ? 8 : used;

        pvr_wait_ready();
        pvr_scene_begin();

        for(g = 0; g < n; g++) {
            x = 40 + 70 * g;
            pt = used == 8 || !(g & 1);

            if(g)
                pvr_list_continue();

            pvr_list_begin(PVR_LIST_OP_POLY);
            quad(PVR_LIST_OP_POLY, x, 100, x + 60, 380, 1.0f, stripe[g]);

            if(g)
                quad_cmp(PVR_LIST_OP_POLY, x - 70, 160, x - 10, 200, 0.5f,
                         stripe[g], PVR_DEPTHCMP_ALWAYS);

            pvr_list_finish();

            pvr_list_begin(PVR_LIST_TR_POLY);
            quad_dr(PVR_LIST_TR_POLY, x, 120, x + 60, 200, 2.0f,
                    stripe[(g + 3) & 7]);
            pvr_list_finish();

            if(pt) {
                pvr_list_begin(PVR_LIST_PT_POLY);
                quad_dr(PVR_LIST_PT_POLY, x, 300, x + 60, 340, 2.0f,
                        stripe[(g + 5) & 7]);
                pvr_list_finish();
            }
        }

        pvr_scene_finish();
    }

    finish();
    check(name, 10, 10, C_BG);

    for(g = 0; g < 8; g++) {
        x = 70 + 70 * g;
        pt = used == 8 || !(g & 1);

        if(g >= used) {
            check(name, x, 240, C_BG);
            continue;
        }

        check(name, x, 140, stripe[(g + 3) & 7]);
        check(name, x, 180, g + 1 < used ? stripe[g + 1] : stripe[(g + 3) & 7]);
        check(name, x, 240, stripe[g]);
        check(name, x, 320, pt ? stripe[(g + 5) & 7] : stripe[g]);
    }

    pvr_shutdown();
}
#endif

/* One group, as without list continuation: everything in one set of
   lists. */
static void case1(int dma) {
    static const int bins[LIST_COUNT] = {
        PVR_BINSIZE_16, 0, PVR_BINSIZE_16, 0, PVR_BINSIZE_16
    };
    const char *name = single_vbuf ? (dma ? "dma1-1vbuf" : "direct1-1vbuf") :
                       (dma ? "dma1" : "direct1");
    int f;

    start(1, NULL, bins, dma);

    for(f = 0; f < FRAMES; f++) {
        pvr_wait_ready();
        pvr_scene_begin();
        pvr_list_begin(PVR_LIST_OP_POLY);
        quad(PVR_LIST_OP_POLY, 80, 80, 560, 400, 1.0f, C_RED);
        quad(PVR_LIST_OP_POLY, 240, 180, 400, 300, 3.0f, C_YELLOW);
        pvr_list_finish();
        pvr_list_begin(PVR_LIST_TR_POLY);
        quad(PVR_LIST_TR_POLY, 160, 120, 480, 360, 2.0f, C_GREEN);
        pvr_list_finish();
        pvr_list_begin(PVR_LIST_PT_POLY);
        quad(PVR_LIST_PT_POLY, 300, 96, 340, 112, 4.0f, C_MAGENTA);
        pvr_list_finish();
        pvr_scene_finish();
    }

    finish();
    check(name, 10, 10, C_BG);
    check(name, 100, 100, C_RED);
    check(name, 200, 150, C_GREEN);
    check(name, 320, 240, C_YELLOW);
    check(name, 320, 104, C_MAGENTA);
    pvr_shutdown();
}

#if LEVEL >= 1
static void case8(int dma) {
    static const int bins[LIST_COUNT] = { PVR_BINSIZE_16, 0, 0, 0, 0 };
    const char *name = dma ? "dma8" : "direct8";
    int f, g;

    start(8, NULL, bins, dma);

    for(f = 0; f < FRAMES; f++) {
        pvr_wait_ready();
        pvr_scene_begin();

        for(g = 0; g < 8; g++) {
            if(g)
                pvr_list_continue();

            pvr_list_begin(PVR_LIST_OP_POLY);
            quad(PVR_LIST_OP_POLY, 40 + 70 * g, 100, 100 + 70 * g, 380, 1.0f,
                 stripe[g]);
            pvr_list_finish();
        }

        pvr_scene_finish();
    }

    finish();
    check(name, 10, 10, C_BG);

    for(g = 0; g < 8; g++)
        check(name, 70 + 70 * g, 240, stripe[g]);

    pvr_shutdown();
}

/* 300 polygons in one tile in group 1 of 3, 8-word bins. */
static void case_overflow(int dma) {
    static const int bins[LIST_COUNT] = { PVR_BINSIZE_8, 0, 0, 0, 0 };
    const char *name = dma ? "dma-overflow" : "direct-overflow";
    int f, i;

    start(3, NULL, bins, dma);

    for(f = 0; f < FRAMES; f++) {
        pvr_wait_ready();
        pvr_scene_begin();
        pvr_list_begin(PVR_LIST_OP_POLY);
        quad(PVR_LIST_OP_POLY, 80, 80, 560, 400, 1.0f, C_RED);
        pvr_list_finish();
        pvr_list_continue();
        pvr_list_begin(PVR_LIST_OP_POLY);

        for(i = 0; i < 300; i++)
            quad(PVR_LIST_OP_POLY, 484, 100, 500, 116, 2.0f + i * 0.001f,
                 i == 299 ? C_WHITE : C_GREY);

        pvr_list_finish();
        pvr_list_continue();
        pvr_list_begin(PVR_LIST_OP_POLY);
        quad(PVR_LIST_OP_POLY, 240, 180, 400, 300, 3.0f, C_YELLOW);
        pvr_list_finish();
        pvr_scene_finish();
    }

    finish();
    check(name, 100, 100, C_RED);
    check(name, 492, 108, C_WHITE);
    check(name, 320, 240, C_YELLOW);
    pvr_shutdown();
}

/* Three groups with vertex DMA, 60 KB of opaque polygons in the first: the
   time pvr_list_continue() takes (it must not wait for the DMA), and the
   time the next one waits. */
static void case_work(int dma) {
    static const int bins[LIST_COUNT] = { PVR_BINSIZE_16, 0, 0, 0, 0 };
    uint64_t t0, t1, t2, cont = 0, wait = 0;
    int f, i;

    const char *name = dma ? "dma-work" : "direct-work";

    start(3, NULL, bins, dma);

    for(f = 0; f < FRAMES; f++) {
        pvr_wait_ready();
        pvr_scene_begin();
        pvr_list_begin(PVR_LIST_OP_POLY);

        for(i = 0; i < 400; i++)
            quad(PVR_LIST_OP_POLY, 80, 80, 560, 400, 1.0f + i * 0.001f, C_RED);

        pvr_list_finish();
        t0 = timer_us_gettime64();
        pvr_list_continue();
        t1 = timer_us_gettime64();
        pvr_list_begin(PVR_LIST_OP_POLY);
        t2 = timer_us_gettime64();
        quad(PVR_LIST_OP_POLY, 240, 180, 400, 300, 3.0f, C_YELLOW);
        pvr_list_finish();
        pvr_list_continue();
        pvr_scene_finish();

        if(f) {
            cont += t1 - t0;
            wait += t2 - t1;
        }
    }

    finish();
    check(name, 100, 100, C_RED);
    check(name, 320, 240, C_YELLOW);
    printf("LISTCONT %s: continue %lu us, next list begin %lu us\n", name,
           (unsigned long)(cont / (FRAMES - 1)),
           (unsigned long)(wait / (FRAMES - 1)));
    pvr_shutdown();
}

#endif

/* One group with a near green and then a far cyan translucent quad, both
   opaque in colour and with depth compare "always": autosorted, the green
   one shows; presorted, the cyan one, drawn last. */
static void sort1_scene(void) {
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_TR_POLY);
    quad_cmp(PVR_LIST_TR_POLY, 80, 120, 280, 360, 3.0f, C_GREEN,
             PVR_DEPTHCMP_ALWAYS);
    quad_cmp(PVR_LIST_TR_POLY, 80, 120, 280, 360, 2.0f, C_CYAN,
             PVR_DEPTHCMP_ALWAYS);
    pvr_list_finish();
    pvr_scene_finish();
}

static void case_sort1(int dma) {
    static const int bins[LIST_COUNT] = { 0, 0, PVR_BINSIZE_16, 0, 0 };
    const char *name = dma ? "dma-sort1" : "direct-sort1";
    int f, m;

    start(1, NULL, bins, dma);

    for(m = 0; m < 3; m++) {
        pvr_set_presort_mode(m == 1);

        for(f = 0; f < FRAMES; f++) {
            pvr_wait_ready();
            sort1_scene();
        }

        finish();
        check(name, 180, 240, m == 1 ? C_CYAN : C_GREEN);
    }

    /* A mode set right before one scene must hold for the next one too,
       which uses the other TA buffer. */
    pvr_wait_ready();
    pvr_set_presort_mode(true);
    sort1_scene();
    pvr_wait_ready();
    sort1_scene();
    finish();
    check(dma ? "dma-sort1-next" : "direct-sort1-next", 180, 240, C_CYAN);
    pvr_shutdown();
}

/* Modifier volumes. Quad A (red, green inside a volume) on the left and quad
   B (cyan, yellow inside a volume) on the right. Volume set 0 covers the
   left half of each quad, volume set 1 the top half of each.

   With one group, both sets act on both quads. With two groups, quad A and
   set 0 are in group 0, quad B and set 1 in group 1: a volume must only
   act on the quad of its own group. `tr` puts the quads in the translucent
   list and the volumes in the translucent modifier list. */
static void case_mod(int groups, int dma, int tr) {
    static const int bins_op[LIST_COUNT] = {
        PVR_BINSIZE_16, PVR_BINSIZE_16, 0, 0, 0
    };
    static const int bins_tr[LIST_COUNT] = {
        0, 0, PVR_BINSIZE_16, PVR_BINSIZE_16, 0
    };
    pvr_list_t list = tr ? PVR_LIST_TR_POLY : PVR_LIST_OP_POLY;
    pvr_list_t mlist = tr ? PVR_LIST_TR_MOD : PVR_LIST_OP_MOD;
    int two = groups == 2;
    char name[32];
    int f;

    snprintf(name, sizeof(name), "%s-mod%d-%s",
             dma == 2 ? "mixed" : dma ? "dma" : "direct", groups,
             tr ? "tr" : "op");
    start(groups, NULL, tr ? bins_tr : bins_op, dma);

    for(f = 0; f < FRAMES; f++) {
        pvr_wait_ready();
        pvr_scene_begin();
        pvr_list_begin(list);
        quad_mod(list, 80, 120, 300, 360, 1.0f, C_RED, C_GREEN);

        if(!two)
            quad_mod(list, 340, 120, 560, 360, 1.0f, C_CYAN, C_YELLOW);

        pvr_list_finish();
        pvr_list_begin(mlist);
        volume(mlist, 80, 120, 190, 360, 5.0f);
        volume(mlist, 340, 120, 450, 360, 5.0f);

        if(!two) {
            volume(mlist, 80, 120, 300, 240, 6.0f);
            volume(mlist, 340, 120, 560, 240, 6.0f);
        }

        pvr_list_finish();

#if LEVEL >= 1
        if(two) {
            pvr_list_continue();
            pvr_list_begin(list);
            quad_mod(list, 340, 120, 560, 360, 1.0f, C_CYAN, C_YELLOW);
            pvr_list_finish();
            pvr_list_begin(mlist);
            volume(mlist, 80, 120, 300, 240, 6.0f);
            volume(mlist, 340, 120, 560, 240, 6.0f);
            pvr_list_finish();
        }
#endif

        pvr_scene_finish();
    }

    finish();

    /* Quad A: top left (both sets), bottom left (set 0), top right (set 1),
       bottom right (none) */
    check(name, 130, 180, C_GREEN);
    check(name, 130, 300, C_GREEN);
    check(name, 250, 180, two ? C_RED : C_GREEN);
    check(name, 250, 300, C_RED);

    /* Quad B, the same corners */
    check(name, 390, 180, C_YELLOW);
    check(name, 390, 300, two ? C_CYAN : C_YELLOW);
    check(name, 510, 180, C_YELLOW);
    check(name, 510, 300, C_CYAN);
    pvr_shutdown();
}

#if LEVEL >= 2
/* Two groups, each with a near green and then a far cyan translucent quad,
   both opaque in colour and with depth compare "always": an autosorted
   group shows the green one, a presorted group the cyan one, drawn last.
   The modes are changed between scenes, and every mode is rendered for
   several frames, so on both TA buffers. */
static void sort_scene(void) {
    int g;

    pvr_scene_begin();

    for(g = 0; g < 2; g++) {
        if(g)
            pvr_list_continue();

        pvr_list_begin(PVR_LIST_TR_POLY);
        quad_cmp(PVR_LIST_TR_POLY, 80 + 260 * g, 120, 280 + 260 * g, 360, 3.0f,
                 C_GREEN, PVR_DEPTHCMP_ALWAYS);
        quad_cmp(PVR_LIST_TR_POLY, 80 + 260 * g, 120, 280 + 260 * g, 360, 2.0f,
                 C_CYAN, PVR_DEPTHCMP_ALWAYS);
        pvr_list_finish();
    }

    pvr_scene_finish();
}

static void sort_check(const char *name, int presort0, int presort1) {
    int f;

    for(f = 0; f < FRAMES; f++) {
        pvr_wait_ready();
        sort_scene();
    }

    finish();
    check(name, 180, 240, presort0 ? C_CYAN : C_GREEN);
    check(name, 440, 240, presort1 ? C_CYAN : C_GREEN);
}

static void case_sort(int dma) {
    static const int bins[LIST_COUNT] = { 0, 0, PVR_BINSIZE_16, 0, 0 };

    start(2, NULL, bins, dma);
    sort_check(dma ? "dma-sort-aa" : "direct-sort-aa", 0, 0);
    pvr_set_group_presort(0, true);
    sort_check(dma ? "dma-sort-pa" : "direct-sort-pa", 1, 0);
    pvr_set_group_presort(0, false);
    pvr_set_group_presort(1, true);
    sort_check(dma ? "dma-sort-ap" : "direct-sort-ap", 0, 1);
    pvr_set_presort_mode(true);
    sort_check(dma ? "dma-sort-pp" : "direct-sort-pp", 1, 1);
    pvr_set_presort_mode(false);
    sort_check(dma ? "dma-sort-aa2" : "direct-sort-aa2", 0, 0);

    /* A mode set right before one scene must hold for the next one too,
       which uses the other TA buffer. */
    pvr_wait_ready();
    pvr_set_group_presort(1, true);
    sort_scene();
    pvr_wait_ready();
    sort_scene();
    finish();
    check(dma ? "dma-sort-next" : "direct-sort-next", 180, 240, C_GREEN);
    check(dma ? "dma-sort-next" : "direct-sort-next", 440, 240, C_CYAN);
    pvr_shutdown();
}

#endif

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    printf("LISTCONT FSAA=%d\n", FSAA);

    case1(0);
    case1(1);
    case_sort1(0);
    case_sort1(1);
    case_mod(1, 0, 0);
    case_mod(1, 1, 0);
    case_mod(1, 0, 1);
    case_mod(1, 1, 1);
#if LEVEL >= 1
    case_mod(2, 0, 0);
    case_mod(2, 1, 0);
    case_mod(2, 2, 0);
    case_mod(2, 0, 1);
    case_mod(2, 1, 1);
    case3(0, 0);
    case3(1, 0);
    case3(2, 0);
    case_work(0);
    case_work(1);
    case8(0);
    case8(1);
    case_flush(8);
    case_flush(3);
    case_overflow(0);
    case_overflow(1);
#endif
#if LEVEL >= 2
    case_sort(0);
    case_sort(1);
#endif
#if LEVEL >= 3
    case3(0, 1);
    case3(1, 1);
    case3(2, 1);
#endif

    single_vbuf = 1;
    case1(0);
    case1(1);
    case_sort1(0);
#if LEVEL >= 1
    case3(0, 0);
    case8(1);
    case_overflow(0);
#endif
#if LEVEL >= 3
    case3(1, 1);
    case3(2, 1);
#endif
    single_vbuf = 0;

    printf("LISTCONT RESULT: %s (%d of %d pixels wrong)\n",
           failures ? "FAIL" : "PASS", failures, checks);

    return 0;
}
