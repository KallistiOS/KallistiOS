/* KallistiOS ##version##

   syscalls.c

   Copyright (C) 2024 Andy Barajas
*/

#include <errno.h>
#include <stdio.h>

#include <dc/syscalls.h>
#include <dc/memory.h>

#include <kos/irq.h>
#include <kos/thread.h>

#include "g1_bus.h"
#include "syscall_font_internal.h"

uint8_t *syscall_font_address_raw(void);
int syscall_font_lock_raw(void);
void syscall_font_unlock_raw(void);

#ifndef __NAOMI__
static kthread_t *font_owner;
static bool font_locked;

bool syscall_font_owned_by_current(void) {
    irq_disable_scoped();
    return font_locked && !irq_inside_int() && font_owner == thd_get_current();
}

/* Firmware vectors are admitted only in thread or masked boot context.
   Preserve the busy error when an interrupt preempted a G1 owner. */
static int firmware_rom_lock(bool wait) {
    if(syscall_font_owned_by_current()) {
        errno = EDEADLK;
        return -1;
    }

    if(g1_bus_rom_lock(wait) < 0)
        return -1;
    if(irq_inside_int()) {
        g1_bus_rom_unlock();
        errno = EPERM;
        return -1;
    }

    return 0;
}

static int font_lock(bool wait) {
    if(firmware_rom_lock(wait) < 0)
        return -1;

    irq_disable_scoped();
    if(syscall_font_lock_raw() != 0) {
        g1_bus_rom_unlock();
        errno = EBUSY;
        return -1;
    }

    font_owner = thd_get_current();
    font_locked = true;
    return 0;
}

int syscall_font_lock(void) {
    return font_lock(false);
}

int syscall_font_lock_wait(void) {
    while(font_lock(true) < 0) {
        if(errno != EBUSY || !g1_bus_rom_can_wait())
            return -1;
        thd_sleep(1);
    }

    return 0;
}

void syscall_font_unlock(void) {
    irq_disable_scoped();
    if(!syscall_font_owned_by_current()) {
        errno = EPERM;
        return;
    }

    syscall_font_unlock_raw();
    font_locked = false;
    font_owner = NULL;
    g1_bus_rom_unlock();
}

uint8_t *syscall_font_address(void) {
    bool owned = syscall_font_owned_by_current();
    if(!owned && firmware_rom_lock(true) < 0)
        return NULL;

    irq_disable_scoped();
    uint8_t *address = syscall_font_address_raw();
    if(!owned)
        g1_bus_rom_unlock();
    if(!address)
        errno = EIO;
    return address;
}
#else
/* NAOMI does not link the Dreamcast G1 owner. Retain the raw firmware ABI. */
int syscall_font_lock(void) {
    return syscall_font_lock_raw();
}

void syscall_font_unlock(void) {
    syscall_font_unlock_raw();
}

uint8_t *syscall_font_address(void) {
    return syscall_font_address_raw();
}
#endif

/*
    This module along with syscall_font.s contains functions for accessing 
    the Dreamcast's system calls.
*/

/*  
    Each system call is performed via an indirect vector (VEC_*). This means 
    that rather than calling a fixed address, a function pointer is fetched 
    from the fixed address and the call goes through this pointer.
*/
#define VEC_SYSINFO       (MEM_AREA_P1_BASE | 0x0C0000B0)
#define VEC_BIOFONT       (MEM_AREA_P1_BASE | 0x0C0000B4)
#define VEC_FLASHROM      (MEM_AREA_P1_BASE | 0x0C0000B8)
#define VEC_MISC_GDROM    (MEM_AREA_P1_BASE | 0x0C0000BC)
#define VEC_GDROM2        (MEM_AREA_P1_BASE | 0x0C0000C0)
#define VEC_SYSTEM        (MEM_AREA_P1_BASE | 0x0C0000E0)

/*
    For each indirect vector there is a number of different functions (FUNC_*) 
    available.  For the VEC_MISC_GDROM vector we have to also supply a super 
    function (SUPER_FUNC_*) to have access to functions (FUNC_*) for either
    MISC or GDROM system calls.
*/

/* SYSINFO functions */
#define FUNC_SYSINFO_INIT     0
#define FUNC_SYSINFO_ICON     2
#define FUNC_SYSINFO_ID       3

/* ROMFONT functions */
#define FUNC_ROMFONT_ADDRESS  0
#define FUNC_ROMFONT_LOCK     1
#define FUNC_ROMFONT_UNLOCK   2

/* FLASHROM functions */
#define FUNC_FLASHROM_INFO    0
#define FUNC_FLASHROM_READ    1
#define FUNC_FLASHROM_WRITE   2
#define FUNC_FLASHROM_DELETE  3

/* MISC/GDROM super functions */
#define SUPER_FUNC_MISC       -1
#define SUPER_FUNC_GDROM      0

/* MISC functions */
#define FUNC_MISC_INIT        0
#define FUNC_MISC_SETVECTOR   1

/* GDROM functions */
#define FUNC_GDROM_SEND_COMMAND     0
#define FUNC_GDROM_CHECK_COMMAND    1
#define FUNC_GDROM_EXEC_SERVER      2
#define FUNC_GDROM_INIT             3
#define FUNC_GDROM_DRIVE_STATUS     4
#define FUNC_GDROM_DMA_CALLBACK     5
#define FUNC_GDROM_DMA_TRANSFER     6
#define FUNC_GDROM_DMA_CHECK        7
#define FUNC_GDROM_ABORT_COMMAND    8
#define FUNC_GDROM_RESET            9
#define FUNC_GDROM_SECTOR_MODE      10
#define FUNC_GDROM_PIO_CALLBACK     11
#define FUNC_GDROM_PIO_TRANSFER     12
#define FUNC_GDROM_PIO_CHECK        13
#define FUNC_GDROM_STUB1            14
#define FUNC_GDROM_STUB2            15

/* SYSTEM functions */
#define FUNC_SYSTEM_RESET           -1
#define FUNC_SYSTEM_BIOS_MENU       1
#define FUNC_SYSTEM_DISC_CHECK      2
#define FUNC_SYSTEM_CD_MENU         3

/* A param we submit when functions have unused variables */
#define PARAM_NA  0

/*
    Macros to easily make syscalls depending on the value we have to return.
    
    We use an indirect vector (VEC_*) to create a function pointer and submit
    params to this function using registers r4-r7. r7, "func" in the macros
    below, is always the function (FUNC_*) selector. Sometimes there is also
    a superfunction (SUPER_FUNC_*) to be selected by register r6. The ROMFONT
    syscalls are a bit peculiar by using r1 instead of r7 to select a function
    so they had to be moved to their own file syscall_font.s.
*/

/* Sets a value of a specified 'type' */
#define MAKE_SYSCALL_SET(vec, func, r4, r5, r6, result, type) do { \
    uintptr_t *syscall_ptr = (uintptr_t *)(vec); \
    type (*bios_call)(uintptr_t, uintptr_t, uintptr_t, uintptr_t) = \
        (type (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t))(*syscall_ptr); \
    result = bios_call((uintptr_t)(r4), (uintptr_t)(r5), \
                       (uintptr_t)(r6), (uintptr_t)(func)); \
} while(0)

/* Returns an int */
#define MAKE_SYSCALL_INT(vec, func, r4, r5, r6) do { \
    uintptr_t *syscall_ptr = (uintptr_t *)(vec); \
    int (*bios_call)(uintptr_t, uintptr_t, uintptr_t, uintptr_t) = \
        (int (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t))(*syscall_ptr); \
    return bios_call((uintptr_t)(r4), (uintptr_t)(r5), \
                     (uintptr_t)(r6), (uintptr_t)(func)); \
} while(0)

/* Returns nothing */
#define MAKE_SYSCALL_VOID(vec, func, r4, r5, r6) do { \
    uintptr_t *syscall_ptr = (uintptr_t *)(vec); \
    void (*bios_call)(uintptr_t, uintptr_t, uintptr_t, uintptr_t) = \
        (void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t))(*syscall_ptr); \
    bios_call((uintptr_t)(r4), (uintptr_t)(r5), \
              (uintptr_t)(r6), (uintptr_t)(func)); \
} while(0)

static int firmware_rom_call(uintptr_t vector, unsigned int function,
                             uintptr_t first, uintptr_t second,
                             uintptr_t third) {
    int result;

#ifndef __NAOMI__
    if(firmware_rom_lock(true) < 0)
        return -1;
    irq_disable_scoped();
#endif
    MAKE_SYSCALL_SET(vector, function, first, second, third, result, int);
#ifndef __NAOMI__
    g1_bus_rom_unlock();
#endif
    return result;
}

void syscall_sysinfo_init(void) {
#ifndef __NAOMI__
    if(firmware_rom_lock(true) < 0)
        return;
    irq_disable_scoped();
#endif
    MAKE_SYSCALL_VOID(VEC_SYSINFO, FUNC_SYSINFO_INIT,
                      PARAM_NA, PARAM_NA, PARAM_NA);
#ifndef __NAOMI__
    g1_bus_rom_unlock();
#endif
}

int syscall_sysinfo_icon(uint32_t icon, uint8_t *dest) {
    return firmware_rom_call(VEC_SYSINFO, FUNC_SYSINFO_ICON,
                             icon, (uintptr_t)dest, PARAM_NA);
}

uint64_t syscall_sysinfo_id(void) {
    uint64_t *id = NULL;

#ifndef __NAOMI__
    if(firmware_rom_lock(true) < 0)
        return 0;
    irq_disable_scoped();
#endif
    MAKE_SYSCALL_SET(VEC_SYSINFO, FUNC_SYSINFO_ID,
                     PARAM_NA, PARAM_NA, PARAM_NA, id, uint64_t *);
    uint64_t result = id ? *id : 0;
#ifndef __NAOMI__
    g1_bus_rom_unlock();
#endif
    return result;
}

int syscall_flashrom_info(uint32_t part, void *info) {
    return firmware_rom_call(VEC_FLASHROM, FUNC_FLASHROM_INFO,
                             part, (uintptr_t)info, PARAM_NA);
}

int syscall_flashrom_read(uint32_t pos, void *dest, size_t n) {
    return firmware_rom_call(VEC_FLASHROM, FUNC_FLASHROM_READ,
                             pos, (uintptr_t)dest, n);
}

int syscall_flashrom_write(uint32_t pos, const void *src, size_t n) {
    return firmware_rom_call(VEC_FLASHROM, FUNC_FLASHROM_WRITE,
                             pos, (uintptr_t)src, n);
}

int syscall_flashrom_delete(uint32_t pos) {
    return firmware_rom_call(VEC_FLASHROM, FUNC_FLASHROM_DELETE,
                             pos, PARAM_NA, PARAM_NA);
}

void syscall_gdrom_init(void) {
    MAKE_SYSCALL_VOID(VEC_MISC_GDROM, FUNC_GDROM_INIT, 
        PARAM_NA, PARAM_NA, SUPER_FUNC_GDROM);
}

void syscall_gdrom_reset(void) {
    MAKE_SYSCALL_VOID(VEC_MISC_GDROM, FUNC_GDROM_RESET, 
        PARAM_NA, PARAM_NA, SUPER_FUNC_GDROM);
}

int syscall_gdrom_check_drive(cd_check_drive_status_t *status) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_DRIVE_STATUS, 
        status, PARAM_NA, SUPER_FUNC_GDROM);
}

gdc_cmd_hnd_t syscall_gdrom_send_command(cd_cmd_code_t cmd, void *params) {
    gdc_cmd_hnd_t request_id = 0;

    MAKE_SYSCALL_SET(VEC_MISC_GDROM, FUNC_GDROM_SEND_COMMAND, 
        cmd, params, SUPER_FUNC_GDROM, request_id, gdc_cmd_hnd_t);
    
    return request_id;
}

cd_cmd_chk_t syscall_gdrom_check_command(gdc_cmd_hnd_t hnd, cd_cmd_chk_status_t *status) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_CHECK_COMMAND, 
        hnd, status, SUPER_FUNC_GDROM);
}

void syscall_gdrom_exec_server(void) {
    MAKE_SYSCALL_VOID(VEC_MISC_GDROM, FUNC_GDROM_EXEC_SERVER, 
        PARAM_NA, PARAM_NA, SUPER_FUNC_GDROM);
}

int syscall_gdrom_abort_command(gdc_cmd_hnd_t hnd) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_ABORT_COMMAND, 
        hnd, PARAM_NA, SUPER_FUNC_GDROM);
}

int syscall_gdrom_sector_mode(cd_sec_mode_params_t *mode) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_SECTOR_MODE, 
        mode, PARAM_NA, SUPER_FUNC_GDROM);
}

void syscall_gdrom_dma_callback(uintptr_t callback, void *param) {
    MAKE_SYSCALL_VOID(VEC_MISC_GDROM, FUNC_GDROM_DMA_CALLBACK, 
        callback, param, SUPER_FUNC_GDROM);
}

int syscall_gdrom_dma_transfer(gdc_cmd_hnd_t hnd, const cd_transfer_params_t *params) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_DMA_TRANSFER, 
        hnd, params, SUPER_FUNC_GDROM);
}

int syscall_gdrom_dma_check(gdc_cmd_hnd_t hnd, size_t *size) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_DMA_CHECK, 
        hnd, size, SUPER_FUNC_GDROM);
}

void syscall_gdrom_pio_callback(uintptr_t callback, void *param) {
    MAKE_SYSCALL_VOID(VEC_MISC_GDROM, FUNC_GDROM_PIO_CALLBACK, 
        callback, param, SUPER_FUNC_GDROM);
}

int syscall_gdrom_pio_transfer(gdc_cmd_hnd_t hnd, const cd_transfer_params_t *params) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_PIO_TRANSFER, 
        hnd, params, SUPER_FUNC_GDROM);
}

int syscall_gdrom_pio_check(gdc_cmd_hnd_t hnd, size_t *size) {
     MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_GDROM_PIO_CHECK, 
        hnd, size, SUPER_FUNC_GDROM);
}

int syscall_misc_init(void) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_MISC_INIT, 
        PARAM_NA, PARAM_NA, SUPER_FUNC_MISC);
}

int syscall_misc_setvector(uint32_t super, uintptr_t handler) {
    MAKE_SYSCALL_INT(VEC_MISC_GDROM, FUNC_MISC_SETVECTOR, 
        super, handler, SUPER_FUNC_MISC);
}

/* Function pointer type definition for system call functions. */
typedef void (*system_func)(int) __noreturn;

int syscall_system_disc_check(void) {
    int (*system)(int) = (int (*)(int))(*((uintptr_t *) VEC_SYSTEM));
    return system(FUNC_SYSTEM_DISC_CHECK);
}

void syscall_system_reset(void) {
    system_func system = (system_func)(*((uintptr_t *) VEC_SYSTEM));
    system(FUNC_SYSTEM_RESET);
}

void syscall_system_bios_menu(void) {
    system_func system = (system_func)(*((uintptr_t *) VEC_SYSTEM));
    system(FUNC_SYSTEM_BIOS_MENU);
}

void syscall_system_cd_menu(void) {
    system_func system = (system_func)(*((uintptr_t *) VEC_SYSTEM));
    system(FUNC_SYSTEM_CD_MENU);
}
