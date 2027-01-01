/* KallistiOS ##version##

   pvr_buffers.c
   Copyright (C) 2002, 2004 Megan Potter
   Copyright (C) 2014 Lawrence Sebald

 */

#include <assert.h>
#include <stdio.h>
#include <dc/pvr.h>
#include <dc/video.h>
#include <kos/regfield.h>

#include <string.h>
#include "pvr_internal.h"

/*

  This module handles buffer allocation for the structures that the
  TA feed into, and which the ISP/TSP read from during the scene
  rendering.

*/


/* There's quite a bit of byte vs word conversion in this file
 * these macros just help make that more readable */
#define BYTES_TO_WORDS(x) ((x) >> 2)
#define WORDS_TO_BYTES(x) ((x) << 2)

/* Control word flags of group g's region array entries. */
static uint32_t pvr_group_flags(int g) {
    uint32_t flags = 0;

    if(pvr_state.group_presort & BIT(g))
        flags |= PVR_RA_PRESORT;

    /* Every group after the first keeps the depth and colour of the tile, and
       every group before the last keeps the tile on chip. */
    if(g > 0)
        flags |= PVR_RA_ZKEEP;

    if(g < pvr_state.group_count - 1)
        flags |= PVR_RA_NO_WRITEOUT;

    return flags;
}

/* What a tile matrix's contents depend on, apart from the buffer layout. */
static uint32_t pvr_tile_matrix_key(void) {
    return pvr_state.group_presort;
}

/* Fill Tile Matrix buffers. This function takes a base address and sets up
   the rendering structures there. Each tile of the screen (32x32) receives
   a small buffer space, once per list group. */
static void pvr_init_tile_matrix(int which) {
    volatile pvr_ta_buffers_t   *buf;
    int     x, y, g, i, tn;
    uint32_t      *vr;  /* Note: We're working in 4-byte pointer maths in this function */
    uint32_t      opb;

    vr = (uint32_t *)PVR_RAM_BASE;
    buf = pvr_state.ta_buffers + which;

    /*
        FIXME? Is this header necessary? If we're moving the tilematrix
        register to after it, how does the Dreamcast know this is here?
    */

    /* Header of zeros */
    vr += BYTES_TO_WORDS(buf->tile_matrix - PVR_TILE_MATRIX_HEADER_SIZE);

    for(x = 0; x < PVR_TILE_MATRIX_HEADER_SIZE; x += 4)
        * vr++ = 0;

    /* Initial init tile */
    vr[0] = PVR_RA_NO_WRITEOUT;
    vr[1] = PVR_RA_LIST_EMPTY;
    vr[2] = PVR_RA_LIST_EMPTY;
    vr[3] = PVR_RA_LIST_EMPTY;
    vr[4] = PVR_RA_LIST_EMPTY;
    vr[5] = PVR_RA_LIST_EMPTY;
    vr += PVR_RA_ENTRY_WORDS;

    /*
        This sets up the addresses for each list, for each tile in the
        memory we allocate in pvr_allocate_buffers. If a list isn't enabled
        for a tile, then we set the address to 0x80000000 which tells the PVR
        to ignore it.

        Memory for each frame is arranged sort-of like this:

        [vertex_buffer | object pointer buffers | tilematrix header | tile matrix]

        With a single vertex buffer, the vertex buffer instead sits alone in
        the first half of VRAM and the rest in the second half (see
        pvr_allocate_buffers).

        This is the tile matrix setup. A tile has one entry per list group,
        in group order. Each group has its own first object pointer blocks,
        one group after the other, each list's blocks after the previous
        list's.
    */

    for(x = 0; x < pvr_state.tw; x++) {
        for(y = 0; y < pvr_state.th; y++) {
            tn = (pvr_state.tw * y) + x;

            for(g = 0; g < pvr_state.group_count; g++) {
                /* Control word */
                vr[0] = PVR_RA_TILE_Y(y) | PVR_RA_TILE_X(x) | pvr_group_flags(g);

                /* Opaque poly, opaque volume mod, translucent poly,
                   translucent volume mod and punch-thru poly buffers */
                opb = buf->opb + pvr_state.groups[g].opb;

                for(i = 0; i < PVR_OPB_COUNT; i++) {
                    if(pvr_state.groups[g].lists & BIT(i)) {
                        vr[1 + i] = opb + (pvr_state.groups[g].bin_size[i] * tn);
                        opb += pvr_state.groups[g].bin_size[i] * pvr_state.tw * pvr_state.th;
                    }
                    else {
                        vr[1 + i] = PVR_RA_LIST_EMPTY;
                    }
                }

                vr += PVR_RA_ENTRY_WORDS;
            }
        }
    }

    vr[-PVR_RA_ENTRY_WORDS] |= PVR_RA_LAST;

    buf->tile_matrix_key = pvr_tile_matrix_key();
}

/* Fill all tile matrices */
void pvr_init_tile_matrices(void) {
    int i;

    for(i = 0; i < 2; i++)
        pvr_init_tile_matrix(i);
}

/* Rewrite the control words of the given TA buffer's tile matrix */
static void pvr_write_tile_matrix_flags(int which) {
    volatile pvr_ta_buffers_t *buf = pvr_state.ta_buffers + which;
    uint32_t *vr;
    int x, y, g;

    /* Skip the dummy entry */
    vr = (uint32_t *)PVR_RAM_BASE + BYTES_TO_WORDS(buf->tile_matrix) + PVR_RA_ENTRY_WORDS;

    for(x = 0; x < pvr_state.tw; x++) {
        for(y = 0; y < pvr_state.th; y++) {
            for(g = 0; g < pvr_state.group_count; g++) {
                vr[0] = PVR_RA_TILE_Y(y) | PVR_RA_TILE_X(x) | pvr_group_flags(g);
                vr += PVR_RA_ENTRY_WORDS;
            }
        }
    }

    vr[-PVR_RA_ENTRY_WORDS] |= PVR_RA_LAST;

    buf->tile_matrix_key = pvr_tile_matrix_key();
}

void pvr_sync_tile_matrix(int which) {
    if(pvr_state.ta_buffers[which].tile_matrix_key != pvr_tile_matrix_key())
        pvr_write_tile_matrix_flags(which);
}

void pvr_set_presort_mode(bool presort) {
    if(__predict_false(!pvr_state.vbuf_doublebuf))
        pvr_wait_render_done();

    pvr_state.group_presort = presort ? GENMASK(pvr_state.group_count - 1, 0) : 0;
    pvr_write_tile_matrix_flags(pvr_state.ta_target);
}

int pvr_set_group_presort(int group, bool presort) {
    if(group < 0 || group >= pvr_state.group_count)
        return -1;

    if(__predict_false(!pvr_state.vbuf_doublebuf))
        pvr_wait_render_done();

    if(presort)
        pvr_state.group_presort |= BIT(group);
    else
        pvr_state.group_presort &= ~BIT(group);

    pvr_write_tile_matrix_flags(pvr_state.ta_target);

    return 0;
}


/* Allocate PVR buffers given a set of parameters

There's some confusion in here that is explained more fully in pvr_internal.h.

The other confusing thing is that texture ram is a 64-bit multiplexed space
rather than a copy of the flat 32-bit VRAM. So in order to maximize the
available texture RAM, the PVR structures for the two frames are broken
up and placed at 0x000000 and 0x400000.

With a single vertex buffer, only one set of TA structures is needed, so
it is spread across both halves instead, and each frame buffer goes in
whichever half has more room.

*/
int pvr_allocate_buffers(const pvr_init_params_t *params) {
    volatile pvr_ta_buffers_t   *buf;
    volatile pvr_frame_buffers_t    *fbuf;
    int i, g;
    uint32_t  outaddr, sconst, opb_total_size, opb_group_max, half;

    /* Set screen sizes; pvr_init has ensured that we have a valid mode
       and all that by now, so we can freely dig into the vid_mode
       structure here. */
    pvr_state.w = vid_mode->width;
    pvr_state.h = vid_mode->height;
    pvr_state.tw = pvr_state.w / 32;
    pvr_state.th = pvr_state.h / 32;

    /* FSAA -> double the tile buffer width */
    if(pvr_state.fsaa)
        pvr_state.tw *= 2;

    /* We can actually handle non-mod-32 heights pretty easily -- just extend
       the frame buffer a bit, but use a pixel clip for the real mode. */
    if(!__is_aligned(pvr_state.h, 32)) {
        pvr_state.h = (pvr_state.h + 32) & ~31;
        pvr_state.th++;
    }

    pvr_state.tsize_const = ((pvr_state.th - 1) << 16)
                            | ((pvr_state.tw - 1) << 0);

    /* Set clipping parameters */
    pvr_state.zclip = 0.0001f;
    pvr_state.pclip_left = 0;
    pvr_state.pclip_right = vid_mode->width - 1;
    pvr_state.pclip_top = 0;
    pvr_state.pclip_bottom = vid_mode->height - 1;
    pvr_state.pclip_x = (pvr_state.pclip_right << 16) | (pvr_state.pclip_left);
    pvr_state.pclip_y = (pvr_state.pclip_bottom << 16) | (pvr_state.pclip_top);

    /* Look at active lists and figure out how much to allocate
       for each poly type, in each list group */
    opb_total_size = 0;
    opb_group_max = 0;
    pvr_state.lists_enabled = 0;
    memset((void *)pvr_state.lists_done_target, 0,
           sizeof(pvr_state.lists_done_target));

    for(g = 0; g < pvr_state.group_count; g++) {
        const int *sizes = params->list_groups ?
                           params->list_groups[g].opb_sizes : params->opb_sizes;
        uint32_t group_size = 0;

        /* Previously, we specified BIT(20) to say that the OPB grows "down"
           when the TA needs more than one. To make it grow "up" instead
           (increasing addresses), we set 0 as the default value. */
        pvr_state.groups[g].reg_mask = 0;
        pvr_state.groups[g].lists = 0;
        pvr_state.groups[g].opb = opb_total_size;

        for(i = 0; i < PVR_OPB_COUNT; i++) {
            /* in bytes */
            pvr_state.groups[g].bin_size[i] = WORDS_TO_BYTES(sizes[i]);

            /* Calculate the total size of the OPBs for this list */
            group_size += pvr_state.groups[g].bin_size[i] * pvr_state.tw * pvr_state.th;

            switch(sizes[i]) {
                case PVR_BINSIZE_0:
                    sconst = 0;
                    break;
                case PVR_BINSIZE_8:
                    sconst = 1;
                    break;
                case PVR_BINSIZE_16:
                    sconst = 2;
                    break;
                case PVR_BINSIZE_32:
                    sconst = 3;
                    break;
                default:
                    assert_msg(0, "invalid poly_buf_size");
                    sconst = 2;
                    break;
            }

            if(sconst > 0) {
                pvr_state.groups[g].lists |= BIT(i);
                pvr_state.groups[g].reg_mask |= sconst << (4 * i);
                pvr_state.lists_done_target[i]++;
            }
        }

        pvr_state.lists_enabled |= pvr_state.groups[g].lists;
        opb_total_size += group_size;

        if(group_size > opb_group_max)
            opb_group_max = group_size;
    }

    /* Initialize each buffer set */
    for(i = 0; i < 2; i++) {
        /* Frame 0 goes at 0, Frame 1 goes at 0x400000 (half way) */
        if(i == 0)
            outaddr = 0;
        else
            outaddr = 0x400000;

        /* Select a pvr_buffers_t. Note that there's no good reason
           to allocate the frame buffers at the same time as the TA
           buffers except that it's handy to do it all in one place. */
        buf = pvr_state.ta_buffers + i;
        fbuf = pvr_state.frame_buffers + i;

        /* Vertex buffer */
        buf->vertex = outaddr;
        buf->vertex_size = params->vertex_buf_size;
        outaddr += buf->vertex_size;
        /* N-byte align */
        outaddr = __align_up(outaddr, 128);

        /* Object Pointer Blocks: the first OPBs of every list group, one
           group after the other, then extra space for overflow (when one OPB
           isn't big enough), shared by the groups and sized after the
           largest. */
        buf->opb = outaddr;
        buf->opb_size = opb_total_size;
        buf->opb_overflow_count = params->opb_overflow_count;
        buf->opb_overflow_size = opb_group_max * buf->opb_overflow_count;
        outaddr += buf->opb_size + buf->opb_overflow_size;

        /* N-byte align */
        outaddr = __align_up(outaddr, 128);

        /* Tile Matrix header */
        outaddr += PVR_TILE_MATRIX_HEADER_SIZE;

        /* Tile Matrix */
        buf->tile_matrix = outaddr;
        buf->tile_matrix_size = WORDS_TO_BYTES(PVR_RA_ENTRY_WORDS * (1 + pvr_state.tw * pvr_state.th * pvr_state.group_count));
        outaddr += buf->tile_matrix_size;

        /* N-byte align */
        outaddr = __align_up(outaddr, 128);

        /* Output buffer */
        fbuf->frame = outaddr;
        fbuf->frame_size = pvr_state.w * pvr_state.h * vid_pmode_bpp[vid_mode->pm];
        outaddr += fbuf->frame_size;

        /* N-byte align */
        outaddr = __align_up(outaddr, 128);
    }

    /* What each half of VRAM holds */
    half = outaddr - 0x400000;

    /* With a single vertex buffer, only set 0's TA structures are ever used,
       so set 1's copy at 0x400000 is wasted, and since textures start at the
       same offset in both halves, that space can't hold textures either.
       Re-lay set 0 out across both halves instead: the vertex buffer alone
       in half 0, the OPBs and tile matrix in half 1, and each frame buffer
       in whichever half is less full. */
    if(!pvr_state.vbuf_doublebuf) {
        uint32_t half0, half1, delta;

        buf = pvr_state.ta_buffers;

        /* Half 0: the vertex buffer, already at 0 */
        half0 = __align_up(buf->vertex_size, 128);

        /* Half 1: move the OPBs and tile matrix up from half 0 */
        delta = 0x400000 - buf->opb;
        buf->opb += delta;
        buf->tile_matrix += delta;
        half1 = __align_up(buf->tile_matrix + buf->tile_matrix_size, 128) - 0x400000;

        /* Each frame buffer goes in whichever half is less full */
        for(i = 0; i < 2; i++) {
            fbuf = pvr_state.frame_buffers + i;

            if(half0 <= half1) {
                fbuf->frame = half0;
                half0 = __align_up(half0 + fbuf->frame_size, 128);
            }
            else {
                fbuf->frame = 0x400000 + half1;
                half1 = __align_up(half1 + fbuf->frame_size, 128);
            }
        }

        /* Set 1 is never used in this mode; keep it a copy of set 0 */
        pvr_state.ta_buffers[1] = pvr_state.ta_buffers[0];

        /* The fuller of the two halves counts */
        half = half0 > half1 ? half0 : half1;
    }

    /* The buffers may take more than there is, with many list groups or
       large bins in particular. */
    if(half > 0x400000)
        return -1;

    /* Texture ram is whatever is left */
    pvr_state.texture_base = half * 2;

#if 0
    dbglog(DBG_KDEBUG, "pvr: initialized PVR buffers:\n");
    dbglog(DBG_KDEBUG, "  texture RAM begins at %08lx\n", pvr_state.texture_base);

    for(i = 0; i < 2; i++) {
        buf = pvr_state.ta_buffers + i;
        fbuf = pvr_state.frame_buffers + i;
        dbglog(DBG_KDEBUG, "  vertex/vertex_size: %08lx/%08lx\n", buf->vertex, buf->vertex_size);
        dbglog(DBG_KDEBUG, "  opb base/opb_size: %08lx/%08lx\n", buf->opb, buf->opb_size);
        dbglog(DBG_KDEBUG, "  opbs per type: %08lx %08lx %08lx %08lx %08lx\n",
               buf->opb_type[0],
               buf->opb_type[1],
               buf->opb_type[2],
               buf->opb_type[3],
               buf->opb_type[4]);
        dbglog(DBG_KDEBUG, "  tile_matrix/tile_matrix_size: %08lx/%08lx\n", buf->tile_matrix, buf->tile_matrix_size);
        dbglog(DBG_KDEBUG, "  frame/frame_size: %08lx/%08lx\n", fbuf->frame, fbuf->frame_size);
    }

    dbglog(DBG_KDEBUG, "  list_mask %08lx\n", pvr_state.groups[0].reg_mask);
    dbglog(DBG_KDEBUG, "  w/h = %d/%d, tw/th = %d/%d\n", pvr_state.w, pvr_state.h,
           pvr_state.tw, pvr_state.th);
    dbglog(DBG_KDEBUG, "  zclip %08lx\n", *((uint32_t *)&pvr_state.zclip));
    dbglog(DBG_KDEBUG, "  pclip_left/right %08lx/%08lx\n", pvr_state.pclip_left, pvr_state.pclip_right);
    dbglog(DBG_KDEBUG, "  pclip_top/bottom %08lx/%08lx\n", pvr_state.pclip_top, pvr_state.pclip_bottom);
    dbglog(DBG_KDEBUG, "  lists_enabled %08lx\n", pvr_state.lists_enabled);
    dbglog(DBG_KDEBUG, "Free texture memory: %ld bytes\n",
           0x800000 - pvr_state.texture_base);
#endif  /* !NDEBUG */

    return 0;
}
