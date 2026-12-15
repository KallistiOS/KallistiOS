/* KallistiOS ##version##

   hardware.c
   Copyright (C) 2000-2001 Megan Potter
   Copyright (C) 2013 Lawrence Sebald
*/

#include <stdbool.h>
#include <arch/arch.h>
#include <kos/init.h>
#include <kos/platform.h>
#include <dc/spu.h>
#include <dc/video.h>
#include <dc/cdrom.h>
#include <dc/asic.h>
#include <dc/maple.h>
#include <dc/net/broadband_adapter.h>
#include <dc/net/lan_adapter.h>
#include <dc/net/w5500_adapter.h>
#include <dc/vblank.h>
#include "g2dma_internal.h"
#include "../sound/snd_mem_reservation.h"
#include <errno.h>

static int initted = 0;
static uint32_t sysmode;

#define SYSMODE_REG 0xA05F74B0

int hardware_sys_mode(int *region) {
    if(region)
        *region = sysmode & 0x0F;

    return (sysmode >> 4) & 0x0F;
}

int hardware_sys_init(void) {
    /* Setup ASIC stuff */
    asic_init();

    /* VBlank multiplexer */
    vblank_init();

    sysmode = *((volatile uint32_t *)SYSMODE_REG);
    initted = 1;

    return 0;
}


void eth_init(void) {
    /* Setup network (this won't do anything unless we enable netcore) */
    bba_init();
    la_init();
    w5500_adapter_init(NULL, true);
}

void eth_shutdown(void) {
    la_shutdown();
    bba_shutdown();
    w5500_adapter_shutdown();
}

KOS_INIT_FLAG_WEAK(eth_init, false);
KOS_INIT_FLAG_WEAK(eth_shutdown, false);
KOS_INIT_FLAG_WEAK(maple_init, true);
KOS_INIT_FLAG_WEAK(cdrom_init, true);
KOS_INIT_FLAG_WEAK(cdrom_shutdown, true);

static int hardware_periph_init_rest(void) {
    if(g2_dma_init() < 0)
        return -1;

    if(!KOS_PLATFORM_IS_NAOMI) {
        /* Init CD-ROM.. NOTE: NO GD-ROM SUPPORT. ONLY CDs/CDRs. */
        KOS_INIT_FLAG_CALL(cdrom_init);
    }

    /* Setup maple bus */
    KOS_INIT_FLAG_CALL(maple_init);

    /* Init video */
    vid_init(DEFAULT_VID_MODE, DEFAULT_PIXEL_MODE);

    if(!KOS_PLATFORM_IS_NAOMI)
        KOS_INIT_FLAG_CALL(eth_init);

    initted = 2;

    return 0;
}

int hardware_periph_init_boot(void) {
    spu_init_boot();
    return hardware_periph_init_rest();
}

int hardware_periph_init(void) {
    if(snd_mem_reconfigure_begin() < 0)
        return -1;
    if(spu_init_in_transition() < 0 || hardware_periph_init_rest() < 0) {
        int error = errno;
        (void)snd_mem_reconfigure_end();
        errno = error;
        return -1;
    }
    return snd_mem_reconfigure_end();
}

KOS_INIT_FLAG_WEAK(maple_shutdown, true);

void hardware_shutdown(void) {
    /* A live G1 writer owns its destination until retirement. */
    if(initted == 2 && snd_mem_reconfigure_begin() < 0)
        for(;;)
            arch_sleep();

    switch(initted) {
        case 2:
            if(!KOS_PLATFORM_IS_NAOMI)
                KOS_INIT_FLAG_CALL(eth_shutdown);
            KOS_INIT_FLAG_CALL(maple_shutdown);
            if(!KOS_PLATFORM_IS_NAOMI)
                KOS_INIT_FLAG_CALL(cdrom_shutdown);
            /* Never remove the ASIC route or clear wave RAM under live DMA. */
            if(g2_dma_shutdown_checked() < 0)
                for(;;)
                    arch_sleep();
            if(spu_shutdown_in_transition() < 0 || snd_mem_reconfigure_end() < 0)
                for(;;)
                    arch_sleep();
            vid_shutdown();
            __fallthrough;
        case 1:
            vblank_shutdown();
            asic_shutdown();
            __fallthrough;
        case 0:
            initted = 0;
            return;
    }
}
