/* KallistiOS ##version## */

#ifndef KOS_DC_SYSCALL_FONT_INTERNAL_H
#define KOS_DC_SYSCALL_FONT_INTERNAL_H

/* BIOS drawing waits from schedulable thread context. The public font
   syscall remains a single try, including the firmware lock attempt. */
#include <stdbool.h>

bool syscall_font_owned_by_current(void);
int syscall_font_lock_wait(void);

#endif
