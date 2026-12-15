/* KallistiOS ##version## */
#ifndef __KOS_INTERNAL_G1_DMA_RETIRE_H
#define __KOS_INTERNAL_G1_DMA_RETIRE_H

#include <arch/arch.h>
#include <dc/wdt.h>
#include <kos/irq.h>
#include <kos/timer.h>

#include "g1_bus.h"

/* The caller owns G1 and the DMA buffer. A completion event or GDEN write
   alone cannot authorize firmware, task-file access or buffer release. */
static inline void g1_dma_retire_or_halt(bool stop) {
    if(stop)
        g1_bus_dma_disable();
    if(!g1_bus_dma_in_progress())
        return;

    const uint64_t deadline = timer_ms_gettime64() + 100u;
    while(g1_bus_dma_in_progress()) {
        if(timer_ms_gettime64() >= deadline) {
            irq_mask_t irq_state = irq_disable();
            if(!g1_bus_dma_in_progress()) {
                irq_restore(irq_state);
                return;
            }
            wdt_disable();
            g1_bus_mark_faulted();
            for(;;)
                arch_sleep();
        }
    }
}

#endif
