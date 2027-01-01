/* KallistiOS ##version##

   pvr_misc.c
   Copyright (C) 2002 Megan Potter
   Copyright (C) 2014 Lawrence Sebald

 */

#include <assert.h>
#include <string.h>
#include <float.h>

#include <kos/timer.h>
#include <dc/pvr.h>
#include <dc/video.h>
#include <kos/regfield.h>

#include "pvr_internal.h"

/*
   These are miscellaneous parameters you can set which affect the
   rendering process.
*/

/* Set the background plane color (the area of the screen not covered by
   any other polygons) */
void pvr_set_bg_color(float r, float g, float b) {
    int ir, ig, ib;

    ir = (int)(255 * r);
    ig = (int)(255 * g);
    ib = (int)(255 * b);

    pvr_state.bg_color = (ir << 16) | (ig << 8) | (ib << 0);
}

/* Enable/disable cheap shadow mode and set the cheap shadow scale register. */
void pvr_set_shadow_scale(bool enable, float scale_value) {
    int s = (int)(scale_value * 255);

    PVR_SET(PVR_CHEAP_SHADOW, (enable << 8) | (s & 0xFF));
}

/* Set the Z-Clip value (that is to say the depth of the background layer). */
void pvr_set_zclip(float zc) {
    pvr_state.zclip = zc;
}

/* Return the current VBlank count */
int pvr_get_vbl_count(void) {
    return pvr_state.vbl_count;
}

/* Fill in a statistics structure (above) from current data. This
   is a super-set of frame count. */
int pvr_get_stats(pvr_stats_t *stat) {
    if(!pvr_state.valid)
        return -1;

    assert(stat != NULL);

    stat->enabled_list_mask = pvr_state.lists_enabled;
    stat->vbl_count = pvr_state.vbl_count;
    stat->frame_last_time = pvr_state.frame_last_len;
    stat->reg_last_time = pvr_state.reg_last_len;
    stat->rnd_last_time = pvr_state.rnd_last_len;

    if(stat->frame_last_time != 0)
        stat->frame_rate = 1000000000.0f / stat->frame_last_time;
    else
        stat->frame_rate = -1.0f;

    stat->vtx_buffer_used = pvr_state.vtx_buf_used;
    stat->vtx_buffer_used_max = pvr_state.vtx_buf_used_max;
    stat->opb_overflow_used = pvr_state.opb_ovf_used;
    stat->opb_overflow_used_max = pvr_state.opb_ovf_used_max;
    stat->buf_last_time = pvr_state.buf_last_len;
    stat->frame_count = pvr_state.frame_count;

    return 0;
}

int pvr_vertex_dma_enabled(void) {
    return pvr_state.dma_mode;
}

/******** INTERNAL STUFF ************************************************/

/* Update statistical counters */
void pvr_sync_stats(int event) {
    uint64_t t;
    uint32_t opb_ovf, opb_pos;
    volatile pvr_ta_buffers_t *buf;

    if(event == PVR_SYNC_VBLANK) {
        pvr_state.vbl_count++;
    }
    else {
        /* Get the current time */
        t = timer_ns_gettime64();

        switch(event) {
            case PVR_SYNC_REGSTART:
                pvr_state.reg_start_time = t;
                break;

            case PVR_SYNC_REGDONE:
                pvr_state.reg_last_len = t - pvr_state.reg_start_time;

                buf = pvr_state.ta_buffers + pvr_state.ta_target;
                pvr_state.vtx_buf_used = PVR_GET(PVR_TA_VERTBUF_POS) - buf->vertex;

                if(pvr_state.vtx_buf_used > pvr_state.vtx_buf_used_max)
                    pvr_state.vtx_buf_used_max = pvr_state.vtx_buf_used;

                /* The TA takes overflow bins from the space after the tiles'
                   own, and PVR_TA_OPB_POS is the next free one, counted in
                   32-bit words. Emulators that don't model the OPBs leave it
                   at the address written to PVR_TA_OPB_INIT. */
                opb_ovf = buf->opb + buf->opb_size;
                opb_pos = PVR_GET(PVR_TA_OPB_POS);
                pvr_state.opb_ovf_used = opb_pos == opb_ovf ? 0 : (opb_pos << 2) - opb_ovf;

                if(pvr_state.opb_ovf_used > pvr_state.opb_ovf_used_max)
                    pvr_state.opb_ovf_used_max = pvr_state.opb_ovf_used;

                break;

            case PVR_SYNC_RNDSTART:
                pvr_state.rnd_start_time = t;
                break;

            case PVR_SYNC_RNDDONE:
                pvr_state.rnd_last_len = t - pvr_state.rnd_start_time;
                break;

            case PVR_SYNC_BUFSTART:
                pvr_state.buf_start_time = t;
                break;

            case PVR_SYNC_BUFDONE:
                pvr_state.buf_last_len = t - pvr_state.buf_start_time;
                break;

            case PVR_SYNC_PAGEFLIP:
                pvr_state.frame_last_len = t - pvr_state.frame_last_time;
                pvr_state.frame_last_time = t;
                pvr_state.frame_count++;
                break;
        }
    }
}

/* Synchronize the viewed page with what's in pvr_state */
void pvr_sync_view(void) {
    vid_set_start(pvr_state.frame_buffers[pvr_state.view_target].frame);
}

/* Synchronize the registration buffer with what's in pvr_state */
void pvr_sync_reg_buffer(void) {
    volatile pvr_ta_buffers_t *buf;

    buf = pvr_state.ta_buffers + pvr_state.ta_target;

    /* Reset TA */
    //PVR_SET(PVR_RESET, PVR_RESET_TA);
    //PVR_SET(PVR_RESET, PVR_RESET_NONE);

    /* Set buffer pointers. Until PVR_TA_INIT resets it to PVR_TA_OPB_INIT,
       the TA's OPB position (PVR_TA_OPB_POS) is still where the last scene
       left it, in the other buffer: an OPB end below it raises
       ASIC_EVT_PVR_OPB_OUTOFMEM (every switch from the buffer at 0x400000
       to the one at 0), and an OPB init above the old end does the same on
       the way back. So the end goes out of the way until the TA starts on
       the new OPB, and gets its real value right after.

       The first OPBs of each list group come first, then the overflow OPBs.
       A scene starts with the first group's OPBs and bin sizes. */
    PVR_SET(PVR_TA_OPB_END,         PVR_RAM_SIZE - 4);
    PVR_SET(PVR_TA_OPB_START,       buf->opb);
    PVR_SET(PVR_TA_OPB_INIT,        buf->opb + buf->opb_size);
    PVR_SET(PVR_TA_VERTBUF_START,   buf->vertex);
    PVR_SET(PVR_TA_VERTBUF_END,     buf->vertex + buf->vertex_size);

    /* Misc config parameters */
    PVR_SET(PVR_TILEMAT_CFG,        pvr_state.tsize_const);     /* Tile count: (H/32-1) << 16 | (W/32-1) */
    PVR_SET(PVR_OPB_CFG,            pvr_state.groups[0].reg_mask);   /* List enables */
    PVR_SET(PVR_TA_INIT,            PVR_TA_INIT_GO);            /* Confirm settings */
    (void)PVR_GET(PVR_TA_INIT);

    /* The OPB's real end, now that the position is at its init. The TA
       reads the end as it goes, so this needs no second PVR_TA_INIT. */
    PVR_SET(PVR_TA_OPB_END,         buf->opb + buf->opb_size + buf->opb_overflow_size);

#if 0
    printf("== SYNC REG BUFFER:\n");
    printf("TA_OL_BASE: %08lx\nTA_OL_LIMIT: %08lx\nTA_NEXT_OPB: %08lx\n",
           PVR_GET(TA_OL_BASE), PVR_GET(TA_OL_LIMIT), PVR_GET(TA_NEXT_OPB) << 2);
#endif
}

void pvr_ta_continue_group(int group) {
    volatile pvr_ta_buffers_t *buf = pvr_state.ta_buffers + pvr_state.ta_target;

    /* The next group's object lists start in that group's first OPBs, which
       its region array entries point to (without this, the TA overwrites
       the previous group's first OPBs), with the group's bin sizes; then
       restart list input. Overflow OPBs keep being allocated from where the
       earlier groups left off. */
    PVR_SET(PVR_TA_OPB_START, buf->opb + pvr_state.groups[group].opb);
    PVR_SET(PVR_OPB_CFG, pvr_state.groups[group].reg_mask);

    PVR_SET(PVR_TA_LIST_CONT, BIT(31));
    (void)PVR_GET(PVR_TA_LIST_CONT);
}

/* Begin a render operation that has been queued completely (i.e., the
   opposite of ta_target) */
void pvr_begin_queued_render(void) {
    volatile pvr_ta_buffers_t   *tbuf;
    volatile pvr_frame_buffers_t    *rbuf;
    pvr_bkg_poly_t  *bkg;
    uint32_t      vert_end;
    uint32_t      target_w, target_h;
    int bufn = pvr_state.view_target;
    union {
        float    f;
        uint32_t i;
    } zclip;

    /* Get the appropriate buffer */
    tbuf = pvr_state.ta_buffers + (pvr_state.ta_target ^ pvr_state.vbuf_doublebuf);
    rbuf = pvr_state.frame_buffers + (bufn ^ 1);
    target_w = pvr_state.curr_to_texture ? pvr_state.to_txr_w : (uint32_t)pvr_state.w;
    target_h = pvr_state.curr_to_texture ? pvr_state.to_txr_h : (uint32_t)pvr_state.h;

    /* Calculate background value for below */
    /* Small side note: during setup, the value is originally
       0x01203000... I'm thinking that the upper word signifies
       the length of the background plane list in dwords
       shifted up by 4. */
    vert_end = 0x01000000 | ((PVR_GET(PVR_TA_VERTBUF_POS) - tbuf->vertex) << 1);

    /* Throw the background data on the end of the TA's list */
    bkg = (pvr_bkg_poly_t *)(PVR_RAM_BASE | PVR_GET(PVR_TA_VERTBUF_POS));

    *bkg = (pvr_bkg_poly_t){
        .flags1 = 0x90800000,    /* These are from libdream.. ought to figure out */
        .flags2 = 0x20800440,    /*   what they mean for sure... heh =) */
        .dummy  = 0,
        .x1     = 0.0f,
        .y1     = target_h,
        .z1     = FLT_EPSILON,
        .argb1  = pvr_state.bg_color,
        .x2     = 0.0f,
        .y2     = 0.0f,
        .z2     = FLT_EPSILON,
        .argb2  = pvr_state.bg_color,
        .x3     = target_w,
        .y3     = target_h,
        .z3     = FLT_EPSILON,
        .argb3  = pvr_state.bg_color,
    };

    /* Reset the ISP/TSP, just in case */
    //PVR_SET(PVR_RESET, PVR_RESET_ISPTSP);
    //PVR_SET(PVR_RESET, PVR_RESET_NONE);

    /* Finish up rendering the current frame (into the other buffer) */
    PVR_SET(PVR_ISP_TILEMAT_ADDR, tbuf->tile_matrix);
    PVR_SET(PVR_ISP_VERTBUF_ADDR, tbuf->vertex);

    if(!pvr_state.curr_to_texture)
        PVR_SET(PVR_RENDER_ADDR, rbuf->frame);
    else {
        PVR_SET(PVR_RENDER_ADDR, pvr_state.to_txr_addr | BIT(24));
        PVR_SET(PVR_RENDER_ADDR_2, pvr_state.to_txr_addr | BIT(24));
    }

    PVR_SET(PVR_BGPLANE_CFG, vert_end); /* Bkg plane location */
    zclip.f = pvr_state.zclip;
    PVR_SET(PVR_BGPLANE_Z, zclip.i);
    if(!pvr_state.curr_to_texture) {
        PVR_SET(PVR_PCLIP_X, pvr_state.pclip_x);
        PVR_SET(PVR_PCLIP_Y, pvr_state.pclip_y);
    }
    else {
        PVR_SET(PVR_PCLIP_X, ((target_w - 1) << 16) | 0);
        PVR_SET(PVR_PCLIP_Y, ((target_h - 1) << 16) | 0);
    }

    if(!pvr_state.curr_to_texture)
        PVR_SET(PVR_RENDER_MODULO, (pvr_state.w * vid_pmode_bpp[vid_mode->pm]) / 8);
    else
        PVR_SET(PVR_RENDER_MODULO, pvr_state.to_txr_rp);

    // XXX Do we _really_ need this every time?
    // SETREG(PVR_FB_CFG_2, 0x00000009);        /* Alpha mode */
    PVR_SET(PVR_ISP_START, PVR_ISP_START_GO);   /* Start render */
}

void pvr_blank_polyhdr(int type) {
    pvr_poly_hdr_t poly;

    // Make it.
    pvr_blank_polyhdr_buf(type, &poly);

    // Submit it
    pvr_prim(&poly, sizeof(poly));
}

void pvr_blank_polyhdr_buf(int type, pvr_poly_hdr_t *poly) {
    /* Empty it out */
    memset(poly, 0, sizeof(pvr_poly_hdr_t));

    /* Put in the list type */
    poly->cmd = FIELD_PREP(PVR_TA_CMD_TYPE, type) | 0x80840012;
}

static pvr_ptr_t pvr_get_frame_buffer(bool back) {
    unsigned int idx;
    uint32_t addr;

    irq_disable_scoped();

    /* The front buffer may not have been fully rendered or submitted to the
       video hardware yet. In case this has yet to happen, we want the second
       view target, aka. the one not currently being displayed. */
    idx = pvr_state.view_target ^ (pvr_state.render_busy | pvr_state.render_completed) ^ back;

    addr = pvr_state.frame_buffers[idx].frame & (PVR_RAM_SIZE - 1);

    /* The front buffer is in 32-bit memory, convert its address to make it
       addressable from the 64-bit memory */
    return (pvr_ptr_t)(addr * 2 + PVR_RAM_BASE);
}

pvr_ptr_t pvr_get_front_buffer(void) {
    return pvr_get_frame_buffer(false);
}

pvr_ptr_t pvr_get_back_buffer(void) {
    return pvr_get_frame_buffer(true);
}

int pvr_set_vertical_scale(float factor) {
    uint32_t f16;
    uint32_t cfg;

    if(factor == 0.0f)
        return -1;

    f16 = 1024.0f / factor;

    if(f16 == 0 || f16 >= 65536)
        return -1;

    irq_disable_scoped();

    cfg = PVR_GET(PVR_SCALER_CFG);

    cfg &= ~PVR_SCALER_CFG_VSCALE_FACTOR;
    cfg |= FIELD_PREP(PVR_SCALER_CFG_VSCALE_FACTOR, f16);

    PVR_SET(PVR_SCALER_CFG, cfg);

    return 0;
}
