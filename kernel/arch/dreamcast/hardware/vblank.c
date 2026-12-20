/* KallistiOS ##version##

   kernel/arch/dreamcast/hardware/vblank.c
   Copyright (C)2003 Megan Potter
*/

#include <stdint.h>
#include <stdlib.h>
#include <sys/queue.h>

#include <kos/irq.h>
#include <dc/asic.h>
#include <dc/vblank.h>

/*
   Functions to multiplex the vblank IRQ out to N client routines.
   This module is necessary because a number of things need to hang
   off the vblank IRQ, and chaining is unreliable.
*/

/* Our list of handlers */
struct vblhnd {
    TAILQ_ENTRY(vblhnd) listent;
    asic_evt_handler    handler;
    void                *data;
};
static TAILQ_HEAD(vhlist, vblhnd) vblhnds;

/* Our internal IRQ handler */
static void vblank_handler(uint32_t src, void *data) {
    vblhnd_t *t;

    (void)data;

    TAILQ_FOREACH(t, &vblhnds, listent) {
        t->handler(src, t->data);
    }
}

vblhnd_t *vblank_handler_add(asic_evt_handler hnd, void *data) {
    vblhnd_t *vh = malloc(sizeof(vblhnd_t));

    if(!vh) return NULL;

    /* Disable ints just in case */
    irq_disable_scoped();

    /* Finish filling the struct */
    vh->handler = hnd;
    vh->data = data;

    /* Add it to the list */
    TAILQ_INSERT_TAIL(&vblhnds, vh, listent);

    return vh;
}

void vblank_handler_remove(vblhnd_t *handle) {
    vblhnd_t *t;

    /* Ensure thread safety for tailq access */
    irq_disable_scoped();

    /* Only a handler still in the list: vblank_shutdown() frees them all,
       and the owners that shut down after it (fs_iso9660, the PVR in
       arch_auto_shutdown) must find theirs gone, not unlink and free it
       again. */
    TAILQ_FOREACH(t, &vblhnds, listent) {
        if(t == handle) {
            TAILQ_REMOVE(&vblhnds, t, listent);
            free(t);
            return;
        }
    }
}

int vblank_init(void) {
    /* Setup our data structures */
    TAILQ_INIT(&vblhnds);

    /* Hook and enable the interrupt */
    asic_evt_set_handler(ASIC_EVT_PVR_VBLANK_BEGIN, vblank_handler, NULL);
    asic_evt_enable(ASIC_EVT_PVR_VBLANK_BEGIN, ASIC_IRQ_DEFAULT);

    return 0;
}

int vblank_shutdown(void) {
    vblhnd_t *c, *n;

    /* Disable and unhook the interrupt */
    asic_evt_disable(ASIC_EVT_PVR_VBLANK_BEGIN, ASIC_IRQ_DEFAULT);
    asic_evt_remove_handler(ASIC_EVT_PVR_VBLANK_BEGIN);

    /* Free any allocated handlers */
    TAILQ_FOREACH_SAFE(c, &vblhnds, listent, n) {
        TAILQ_REMOVE(&vblhnds, c, listent);
        free(c);
    }

    TAILQ_INIT(&vblhnds);

    return 0;
}
