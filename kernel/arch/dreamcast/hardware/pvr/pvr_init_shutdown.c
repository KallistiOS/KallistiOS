/* KallistiOS ##version##

   pvr_init_shutdown.c
   Copyright (C) 2002, 2004 Megan Potter

 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dc/pvr.h>
#include <dc/video.h>
#include <dc/asic.h>
#include <dc/vblank.h>
#include <kos/dbglog.h>
#include "pvr_internal.h"

/*

   Initialization and shutdown: stuff you should only ever have to do
   once in your program.

*/

/* Simpler function which initializes the PVR using 16/16 for the opaque
   and translucent lists, and 0's for everything else; 512k of vertex
   buffer. This is equivalent to the old ta_init_defaults() for now. */
int pvr_init_defaults(void) {
    return pvr_init(&pvr_default_params);
}

/* Free the list group state, if pvr_init() allocated it, and leave the
   state with its own single group. */
static void pvr_free_groups(void) {
    if(pvr_state.groups != (pvr_group_t *)&pvr_state.group0)
        free(pvr_state.groups);

    pvr_state.groups = (pvr_group_t *)&pvr_state.group0;
    pvr_state.group_count = 1;
}

/* Initialize the PVR chip to ready status, enabling the specified lists
   and using the specified parameters; note that bins and vertex buffers
   come from the texture memory pool! Expects that a 2D mode was
   initialized already using the vid_* API. */
int pvr_init(const pvr_init_params_t *params) {
    uint16_t vscale = 1024;

    /* If we're already initialized, fail */
    if(pvr_state.valid == 1) {
        dbglog(DBG_WARNING, "pvr: pvr_init called twice!\n");
        return -1;
    }

    /* Make sure we got valid parameters */
    assert(params != NULL);

    /* Make sure that a video mode has been initialized */
    assert(vid_mode != NULL);
    assert(vid_mode->width != 0 && vid_mode->height != 0);

    /* Check for compatibility with 3D stuff */
    if(!__is_aligned(vid_mode->width, 32)) {
        dbglog(DBG_WARNING, "pvr: mode %dx%d isn't usable for 3D (width not multiples of 32)\n",
               vid_mode->width, vid_mode->height);
        return -1;
    }

    /* Check the list group count */
    if(params->list_group_count < 0 ||
       params->list_group_count > PVR_MAX_LIST_GROUPS) {
        dbglog(DBG_ERROR, "pvr: list_group_count %d out of range (0 to %d)\n",
               params->list_group_count, PVR_MAX_LIST_GROUPS);
        return -1;
    }

    /* Check the bin sizes of each list group: valid sizes, at least one
       list per group */
    if(params->list_groups) {
        int g, i, groups = params->list_group_count > 1 ?
                           params->list_group_count : 1;

        for(g = 0; g < groups; g++) {
            const int *sizes = params->list_groups[g].opb_sizes;
            int used = 0;

            for(i = 0; i < PVR_OPB_COUNT; i++) {
                if(sizes[i] != PVR_BINSIZE_0 && sizes[i] != PVR_BINSIZE_8 &&
                   sizes[i] != PVR_BINSIZE_16 && sizes[i] != PVR_BINSIZE_32) {
                    dbglog(DBG_ERROR, "pvr: list group %d: invalid bin size "
                           "%d for list %d\n", g, sizes[i], i);
                    return -1;
                }

                used |= sizes[i];
            }

            if(!used) {
                dbglog(DBG_ERROR, "pvr: list group %d has no list\n", g);
                return -1;
            }
        }
    }

    /* Clear out video memory */
    vid_empty();

    /* Reset all PVR systems (in case it's still doing something) */
    PVR_SET(PVR_RESET, PVR_RESET_ALL);
    PVR_SET(PVR_RESET, PVR_RESET_NONE);

    /* Start off with a nice empty structure */
    memset((void *)&pvr_state, 0, sizeof(pvr_state));

    /* Enable DMA if the user wants that. */
    pvr_state.dma_mode = params->dma_enabled;

    /* Copy over FSAA setting. */
    pvr_state.fsaa = params->fsaa_enabled;

    pvr_state.vbuf_doublebuf = !params->vbuf_doublebuf_disabled;

    /* List groups, and the translucent sort mode of each */
    pvr_state.group_count = params->list_group_count > 1 ?
                            params->list_group_count : 1;
    pvr_state.group_presort = params->autosort_disabled ?
                             GENMASK(pvr_state.group_count - 1, 0) : 0;

    /* The state of each list group: only a scene in several groups needs
       more than the one in pvr_state. */
    if(pvr_state.group_count > 1) {
        pvr_state.groups = calloc(pvr_state.group_count, sizeof(pvr_group_t));

        if(!pvr_state.groups) {
            dbglog(DBG_ERROR, "pvr: out of memory for %d list groups\n",
                   pvr_state.group_count);
            return -1;
        }
    }
    else {
        pvr_state.groups = (pvr_group_t *)&pvr_state.group0;
    }

    /* Everything's clear, do the initial buffer pointer setup */
    if(pvr_allocate_buffers(params) < 0) {
        dbglog(DBG_ERROR, "pvr: the buffers don't fit in VRAM (%d list "
               "group%s)\n", pvr_state.group_count,
               pvr_state.group_count > 1 ? "s" : "");
        pvr_free_groups();
        return -1;
    }

    /* Initialize tile matrices */
    pvr_init_tile_matrices();

    pvr_state.list_reg_open = PVR_LIST_NONE;

    /* Sync all the hardware registers with our pipeline state. */
    pvr_sync_view();
    pvr_sync_reg_buffer();

    /* Clear out our stats */
    pvr_state.vbl_count = 0;
    pvr_state.frame_last_time = 0;
    pvr_state.buf_start_time = 0;
    pvr_state.reg_start_time = 0;
    pvr_state.rnd_start_time = 0;
    pvr_state.frame_last_len = -1;
    pvr_state.buf_last_len = -1;
    pvr_state.reg_last_len = -1;
    pvr_state.rnd_last_len = -1;
    pvr_state.vtx_buf_used = 0;
    pvr_state.vtx_buf_used_max = 0;
    pvr_state.opb_ovf_used = 0;
    pvr_state.opb_ovf_used_max = 0;

    /* If we're on a VGA box, disable vertical smoothing */
    if(vid_mode->cable_type == CT_VGA) {
        dbglog(DBG_KDEBUG, "pvr: disabling vertical scaling for VGA\n");
    } else {
        /* If using an interlaced video mode, enable vertical smoothing ("flicker filter"),
           otherwise disable it */
        if(vid_mode->flags & VID_INTERLACE) {
            dbglog(DBG_KDEBUG, "pvr: enabling vertical scaling for interlaced non-VGA\n");
            vscale++;
        } else {
            dbglog(DBG_KDEBUG, "pvr: disabling vertical scaling for progressive non-VGA\n");
        }
    }

    /* Set horizontal / vertical scale factors */
    PVR_SET(PVR_SCALER_CFG,
            FIELD_PREP(PVR_SCALER_CFG_FSAA, pvr_state.fsaa) |
            FIELD_PREP(PVR_SCALER_CFG_VSCALE_FACTOR, vscale));

    /* Hook the PVR interrupt events on G2 */
    pvr_state.vbl_handle = vblank_handler_add(pvr_vblank_handler, NULL);

    asic_evt_set_handler(ASIC_EVT_PVR_OPAQUEDONE, pvr_int_handler, NULL);
    asic_evt_enable(ASIC_EVT_PVR_OPAQUEDONE, ASIC_IRQ_DEFAULT);
    asic_evt_set_handler(ASIC_EVT_PVR_OPAQUEMODDONE, pvr_int_handler, NULL);
    asic_evt_enable(ASIC_EVT_PVR_OPAQUEMODDONE, ASIC_IRQ_DEFAULT);
    asic_evt_set_handler(ASIC_EVT_PVR_TRANSDONE, pvr_int_handler, NULL);
    asic_evt_enable(ASIC_EVT_PVR_TRANSDONE, ASIC_IRQ_DEFAULT);
    asic_evt_set_handler(ASIC_EVT_PVR_TRANSMODDONE, pvr_int_handler, NULL);
    asic_evt_enable(ASIC_EVT_PVR_TRANSMODDONE, ASIC_IRQ_DEFAULT);
    asic_evt_set_handler(ASIC_EVT_PVR_PTDONE, pvr_int_handler, NULL);
    asic_evt_enable(ASIC_EVT_PVR_PTDONE, ASIC_IRQ_DEFAULT);
    asic_evt_set_handler(ASIC_EVT_PVR_RENDERDONE_TSP, pvr_int_handler, NULL);
    asic_evt_enable(ASIC_EVT_PVR_RENDERDONE_TSP, ASIC_IRQ_DEFAULT);

    /* Hook up interrupt handlers for error events */
    if(__is_defined(PVR_RENDER_DBG)) {
        asic_evt_set_handler(ASIC_EVT_PVR_ISP_OUTOFMEM, pvr_int_handler, NULL);
        asic_evt_enable(ASIC_EVT_PVR_ISP_OUTOFMEM, ASIC_IRQ_DEFAULT);
        asic_evt_set_handler(ASIC_EVT_PVR_STRIP_HALT, pvr_int_handler, NULL);
        asic_evt_enable(ASIC_EVT_PVR_STRIP_HALT, ASIC_IRQ_DEFAULT);
        asic_evt_set_handler(ASIC_EVT_PVR_OPB_OUTOFMEM, pvr_int_handler, NULL);
        asic_evt_enable(ASIC_EVT_PVR_OPB_OUTOFMEM, ASIC_IRQ_DEFAULT);
        asic_evt_set_handler(ASIC_EVT_PVR_TA_INPUT_ERR, pvr_int_handler, NULL);
        asic_evt_enable(ASIC_EVT_PVR_TA_INPUT_ERR, ASIC_IRQ_DEFAULT);
        asic_evt_set_handler(ASIC_EVT_PVR_TA_INPUT_OVERFLOW, pvr_int_handler, NULL);
        asic_evt_enable(ASIC_EVT_PVR_TA_INPUT_OVERFLOW, ASIC_IRQ_DEFAULT);
    }

    /* 3d-specific parameters; these are all about rendering and
       nothing to do with setting up the video; some stuff in here
       is still unknown. */
    PVR_SET(PVR_SDRAM_CFG, 0x15d1c951);         /* M (Unknown magic value) */
    PVR_SET(PVR_SDRAM_REFRESH, 0x00000020);     /* M */
    /* PVR_FB_CFG_2 is configured in vid_set_mode() */
    PVR_SET(PVR_FB_BURSTCTRL, 0x00093f39);      /* M */
    PVR_SET(PVR_ISP_FEED_CFG, 0x00800408);      /* M */
    PVR_SET(PVR_TEXTURE_CLIP, 0x00000000);      /* texture clip distance */
    PVR_SET(PVR_SPANSORT_CFG, 0x00000101);      /* M */
    pvr_fog_table_color(0.0f, 0.5f, 0.5f, 0.5f);/* Fog table color */
    pvr_fog_vertex_color(0.5f, 0.5f, 0.5f);     /* Fog vertex color */
    PVR_SET(PVR_COLOR_CLAMP_MIN, PVR_PACK_COLOR(0, 0, 0, 0));   /* color clamp min */
    PVR_SET(PVR_COLOR_CLAMP_MAX, PVR_PACK_COLOR(1, 1, 1, 1));   /* color clamp max */
    PVR_SET(PVR_HALF_OFFSET, 0x00000007);       /* M */
    PVR_SET(PVR_CHEAP_SHADOW, 0x00000001);      /* cheap shadow */
    PVR_SET(PVR_FPU_PARAM_CFG, 0x0027df77);     /* M */
    PVR_SET(PVR_TEXTURE_MODULO, 0x00000000);    /* stride width */
    PVR_SET(PVR_FOG_DENSITY, 0x0000ff07);       /* fog density */
    PVR_SET(PVR_Y_COEFF, 0x00008040);           /* M */

    /* Initialize PVR DMA */
    sem_init((semaphore_t *)&pvr_state.dma_lock, 1);
    pvr_dma_init();

    /* Set us as valid and return success */
    pvr_state.valid = 1;

    /* Validate our memory pool */
    pvr_mem_initialize((pvr_ptr_t)(PVR_RAM_INT_BASE + pvr_state.texture_base), PVR_RAM_SIZE - pvr_state.texture_base);
    pvr_mem_reset();

    return 0;
}

/* Shut down the PVR chip from ready status, leaving it in 2D mode as it
   was before the init. */
int pvr_shutdown(void) {
    if(!pvr_state.valid)
        return -1;

    /* Set us invalid */
    pvr_state.valid = 0;

    /* Stop anything that might be going on */
    PVR_SET(PVR_RESET, PVR_RESET_ALL);
    PVR_SET(PVR_RESET, PVR_RESET_NONE);

    /* Unhook any int handlers */
    vblank_handler_remove(pvr_state.vbl_handle);
    asic_evt_remove_handler(ASIC_EVT_PVR_OPAQUEDONE);
    asic_evt_disable(ASIC_EVT_PVR_OPAQUEDONE, ASIC_IRQ_DEFAULT);
    asic_evt_remove_handler(ASIC_EVT_PVR_OPAQUEMODDONE);
    asic_evt_disable(ASIC_EVT_PVR_OPAQUEMODDONE, ASIC_IRQ_DEFAULT);
    asic_evt_remove_handler(ASIC_EVT_PVR_TRANSDONE);
    asic_evt_disable(ASIC_EVT_PVR_TRANSDONE, ASIC_IRQ_DEFAULT);
    asic_evt_remove_handler(ASIC_EVT_PVR_TRANSMODDONE);
    asic_evt_disable(ASIC_EVT_PVR_TRANSMODDONE, ASIC_IRQ_DEFAULT);
    asic_evt_remove_handler(ASIC_EVT_PVR_PTDONE);
    asic_evt_disable(ASIC_EVT_PVR_PTDONE, ASIC_IRQ_DEFAULT);
    asic_evt_remove_handler(ASIC_EVT_PVR_RENDERDONE_TSP);
    asic_evt_disable(ASIC_EVT_PVR_RENDERDONE_TSP, ASIC_IRQ_DEFAULT);

    /* Shut down PVR DMA */
    pvr_dma_shutdown();

    /* Invalidate our memory pool */
    pvr_mem_initialize((pvr_ptr_t)NULL, 0);
    pvr_mem_reset();

    /* Destroy the mutex */
    sem_destroy((semaphore_t *)&pvr_state.dma_lock);

    /* The interrupt handlers are gone: nothing reads the list groups now */
    pvr_free_groups();

    /* Clear video memory */
    vid_empty();

    /* Reset the frame buffer offset */
    vid_waitvbl();
    vid_set_start(0);

    /* Return success */
    return 0;
}
