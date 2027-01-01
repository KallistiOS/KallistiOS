/* KallistiOS ##version##

   pvr_irq.c
   Copyright (C)2002,2004 Megan Potter

 */

#include <assert.h>
#include <dc/pvr.h>
#include <dc/asic.h>
#include "pvr_internal.h"

#include <kos/dbglog.h>
#include <kos/genwait.h>
#include <kos/regfield.h>
#include <kos/thread.h>

#include <stdio.h>
#include <string.h>

/*
   PVR interrupt handler; the way things are setup, we're gonna get
   one of these for each full vertical refresh and at the completion
   of TA data acceptance. The timing here is pretty critical. We need
   to flip pages during a vertical blank, and then signal to the program
   that it's ok to start playing with TA registers again, or we waste
   rendering time.
*/

/* How long the TA gets to take the lists of a list group, in ms */
#define PVR_GROUP_TIMEOUT_MS 100

/* The TA has been given every list of the group being sent. Once it has
   taken them (their done interrupts), move it on to the next group, if there
   is one, and free the channel for the next group or DMA. Called with
   interrupts disabled. */
static void pvr_group_advance(void) {
    int next = pvr_state.group_next;
    unsigned int i;

    if(!pvr_state.group_fed)
        return;

    if(next) {
        // Usually the done interrupts come before the DMA's, but the order
        // isn't guaranteed.
        for(i = 0; i < PVR_OPB_COUNT; i++) {
            if((pvr_state.groups[next - 1].lists & BIT(i)) &&
               pvr_state.lists_done[i] < pvr_lists_done_by(next - 1, i))
                return;
        }

        pvr_ta_continue_group(next);
    }
    else {
        // That was the scene's last group: its buffers are empty again.
        pvr_state.dma_buffers[pvr_state.dma_target].ready = 0;
    }

    pvr_state.group_fed = 0;
    sem_signal((semaphore_t *)&pvr_state.dma_lock);

    if(irq_inside_int())
        thd_schedule(true);
}

// Find the next list to DMA out, start the DMA and chain back to us upon
// completion. If we have none left to do, the TA has the whole group.
static void dma_next_list(void *thread) {
    volatile pvr_dma_buffers_t *b;
    unsigned int i;

    // Get the buffers the lists are sent from.
    b = pvr_state.dma_buffers + pvr_state.dma_target;

    if(pvr_state.lists_to_dma) {
        i = __builtin_ctz(pvr_state.lists_to_dma);

        // Mark this list as processed.
        pvr_state.lists_to_dma &= ~BIT(i);

        // Start the DMA transfer, chaining to ourselves.
        pvr_dma_load_ta(b->base[i] + pvr_state.dma_start[i],
                        pvr_state.dma_end[i] - pvr_state.dma_start[i], 0,
                        dma_next_list, thread);
        return;
    }

    pvr_state.group_fed = 1;
    pvr_group_advance();
}

/* Take the channel. If the TA never finishes the lists of the group sent
   before (a list it has no room for, say), go on without it after a while,
   so that the scene ends. */
static void pvr_group_lock(void) {
    unsigned int i;
    int g;

    while(sem_wait_timed((semaphore_t *)&pvr_state.dma_lock,
                         PVR_GROUP_TIMEOUT_MS) < 0) {
        irq_disable_scoped();

        if(pvr_state.group_fed) {
            g = pvr_state.group_next - 1;

            dbglog(DBG_WARNING, "pvr: timed out waiting for the lists of "
                   "list group %d\n", g);

            /* Say which lists the TA didn't finish. */
            for(i = 0; g >= 0 && i < PVR_OPB_COUNT; i++) {
                if((pvr_state.groups[g].lists & BIT(i)) &&
                   pvr_state.lists_done[i] < pvr_lists_done_by(g, i))
                    dbglog(DBG_WARNING, "pvr:   list %u: %d done interrupts, "
                           "expected %d\n", i, pvr_state.lists_done[i],
                           pvr_lists_done_by(g, i));
            }

            if(pvr_state.group_next)
                pvr_ta_continue_group(pvr_state.group_next);

            pvr_state.group_fed = 0;
            sem_signal((semaphore_t *)&pvr_state.dma_lock);
        }
    }
}

void pvr_group_send(uint32_t lists, int next) {
    volatile pvr_dma_buffers_t *b = pvr_state.dma_buffers + pvr_state.ram_target;
    unsigned int i;

    pvr_group_lock();

    irq_disable_scoped();

    pvr_state.dma_target = pvr_state.ram_target;
    pvr_state.lists_to_dma = lists;
    pvr_state.group_next = next;
    pvr_state.group_sync = 1;

    // The part of each buffer written since the group before.
    for(i = 0; i < PVR_OPB_COUNT; i++) {
        if(lists & BIT(i)) {
            pvr_state.dma_start[i] = pvr_state.dma_sent[i];
            pvr_state.dma_end[i] = b->ptr[i];
            pvr_state.dma_sent[i] = b->ptr[i];
        }
    }

    // Begin DMAing the first list.
    dma_next_list(thd_get_current());
}

void pvr_group_sync(void) {
    if(!pvr_state.group_sync)
        return;

    pvr_group_lock();
    sem_signal((semaphore_t *)&pvr_state.dma_lock);

    pvr_state.group_sync = 0;
}

/* A list-done interrupt arrived. With several list groups, a list finishes
   once per group that has it; the list counts as transferred after the
   last of those, so that the render starts only once the whole scene is in.
   Counting (rather than resetting a mask at each group) also keeps a late
   interrupt from an earlier group from being mistaken for one of the next
   group. The done interrupts of a group's lists let the next group go. */
static inline void pvr_list_done(pvr_list_t list) {
    if(++pvr_state.lists_done[list] >= pvr_state.lists_done_target[list])
        pvr_state.lists_transferred |= BIT(list);

    pvr_group_advance();
}

static void pvr_render_lists(void) {
    if(pvr_state.ta_busy
       && !pvr_state.render_busy
       && (!pvr_state.render_completed || pvr_state.curr_to_texture)
       && pvr_state.lists_transferred == pvr_state.lists_enabled) {

        /* XXX Note:
           For some reason, the render must be started _before_ we sync
           to the new reg buffers. The only reasons I can think of for this
           are that there may be something in the reg sync that messes up
           the render in progress, or we are misusing some bits somewhere. */

        // Begin rendering from the dirty TA buffer into the clean
        // frame buffer.
        pvr_state.ta_target ^= pvr_state.vbuf_doublebuf;
        pvr_begin_queued_render();
        pvr_state.render_busy = 1;
        pvr_sync_stats(PVR_SYNC_RNDSTART);

        // Switch to the clean TA buffer.
        pvr_state.lists_transferred = 0;
        memset((void *)pvr_state.lists_done, 0, sizeof(pvr_state.lists_done));
        pvr_sync_reg_buffer();

        // The TA is no longer busy.
        pvr_state.ta_busy = 0;

        pvr_state.was_to_texture = pvr_state.curr_to_texture;

        // Signal the client code to continue onwards.
        genwait_wake_all((void *)&pvr_state.ta_busy);
        thd_schedule(true);
    }
}

void pvr_vblank_handler(uint32_t code, void *data) {
    (void)code;
    (void)data;

    pvr_sync_stats(PVR_SYNC_VBLANK);

    // If the render-done interrupt has fired then we are ready to flip to the
    // new frame buffer.
    if(pvr_state.render_completed) {
        // Handle PVR stats
        pvr_sync_stats(PVR_SYNC_PAGEFLIP);

        // Switch view address to the "good" buffer
        pvr_state.view_target ^= 1;

        pvr_sync_view();

        // Clear the render completed flag.
        pvr_state.render_completed = 0;
    }

    // We may have a pending render, that couldn't be done as the previous
    // render wasn't flipped yet; do it now.
    pvr_render_lists();
}

void pvr_int_handler(uint32_t code, void *data) {
    (void)data;

    // What kind of event did we get?
    switch(code) {
        case ASIC_EVT_PVR_OPAQUEDONE:
            pvr_list_done(PVR_LIST_OP_POLY);
            break;
        case ASIC_EVT_PVR_TRANSDONE:
            pvr_list_done(PVR_LIST_TR_POLY);
            break;
        case ASIC_EVT_PVR_OPAQUEMODDONE:
            pvr_list_done(PVR_LIST_OP_MOD);
            break;
        case ASIC_EVT_PVR_TRANSMODDONE:
            pvr_list_done(PVR_LIST_TR_MOD);
            break;
        case ASIC_EVT_PVR_PTDONE:
            pvr_list_done(PVR_LIST_PT_POLY);
            break;
        case ASIC_EVT_PVR_RENDERDONE_TSP:
            pvr_state.render_busy = 0;
            if(!pvr_state.was_to_texture)
                pvr_state.render_completed = 1;
            pvr_sync_stats(PVR_SYNC_RNDDONE);

            genwait_wake_all((void *)&pvr_state.render_busy);
            break;
    }

    /* Show register values on each interrupt */
    switch (code) {
        case ASIC_EVT_PVR_ISP_OUTOFMEM:
            dbglog(DBG_SOURCE(PVR_RENDER_DBG), "pvr_irq: ASIC_EVT_PVR_ISP_OUTOFMEM\n");
            break;

        case ASIC_EVT_PVR_STRIP_HALT:
            dbglog(DBG_SOURCE(PVR_RENDER_DBG), "pvr_irq: ASIC_EVT_PVR_STRIP_HALT\n");
            break;

        case ASIC_EVT_PVR_OPB_OUTOFMEM:
            dbglog(DBG_SOURCE(PVR_RENDER_DBG), "pvr_irq: ASIC_EVT_PVR_OPB_OUTOFMEM\n"
            "pvr_irq: PVR_TA_OPB_START: %08lx\n"
            "pvr_irq: PVR_TA_OPB_END: %08lx\n"
            "pvr_irq: PVR_TA_OPB_POS: %08lx\n",
            PVR_GET(PVR_TA_OPB_START), PVR_GET(PVR_TA_OPB_END), PVR_GET(PVR_TA_OPB_POS) << 2);
            break;

        case ASIC_EVT_PVR_TA_INPUT_ERR:
            dbglog(DBG_SOURCE(PVR_RENDER_DBG), "pvr_irq: ASIC_EVT_PVR_TA_INPUT_ERR\n");
            break;

        case ASIC_EVT_PVR_TA_INPUT_OVERFLOW:
            dbglog(DBG_SOURCE(PVR_RENDER_DBG), "pvr_irq: ASIC_EVT_PVR_TA_INPUT_OVERFLOW\n");
            break;
    }

    /* Update our stats if we finished all registration */
    switch(code) {
        case ASIC_EVT_PVR_OPAQUEDONE:
        case ASIC_EVT_PVR_TRANSDONE:
        case ASIC_EVT_PVR_OPAQUEMODDONE:
        case ASIC_EVT_PVR_TRANSMODDONE:
        case ASIC_EVT_PVR_PTDONE:

            if(pvr_state.lists_transferred != pvr_state.lists_enabled)
                return;

            pvr_sync_stats(PVR_SYNC_REGDONE);
            break;
    }

    // If all lists are fully transferred and a render is not in progress,
    // we are ready to start rendering.
    pvr_render_lists();
}
