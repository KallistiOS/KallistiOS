/* KallistiOS ##version## */
#ifndef __KOS_INTERNAL_GDROM_BIOS_H
#define __KOS_INTERNAL_GDROM_BIOS_H

#include <dc/syscalls.h>
#include <kos/irq.h>

#include "g1_bus.h"

/* Caller owns the command server. It may start GD-DMA itself. Never enter
   a second firmware vector before Holly reports the engine inactive. */
static inline cd_cmd_chk_t gdrom_bios_service_and_check(
        gdc_cmd_hnd_t handle, cd_cmd_chk_status_t *status) {
    irq_disable_scoped();

    if(!g1_bus_dma_in_progress()) {
        syscall_gdrom_exec_server();
        if(!g1_bus_dma_in_progress())
            return syscall_gdrom_check_command(handle, status);
    }
    return CD_CMD_PROCESSING;
}

#endif
