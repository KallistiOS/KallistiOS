/* KallistiOS ##version##

   g1bus.c
   Copyright (C) 2026 Ruslan Rostovtsev

   G1 bus DMA, timing and locking.
*/

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/queue.h>

#include <dc/asic.h>
#include <dc/g1bus.h>
#include <dc/memory.h>

#include <kos/cache.h>
#include <kos/irq.h>
#include <kos/sem.h>
#include <kos/thread.h>

#define G1BUS_REG_BASE                  0xA05F7000

#define G1BUS_DMA_ADDRESS               (G1BUS_REG_BASE + 0x0404)
#define G1BUS_DMA_LENGTH                (G1BUS_REG_BASE + 0x0408)
#define G1BUS_DMA_DIRECTION             (G1BUS_REG_BASE + 0x040C)
#define G1BUS_DMA_ENABLE                (G1BUS_REG_BASE + 0x0414)
#define G1BUS_DMA_STATUS                (G1BUS_REG_BASE + 0x0418)
#define G1BUS_ROM_READ_WAIT             (G1BUS_REG_BASE + 0x0480)
#define G1BUS_ROM_WRITE_WAIT            (G1BUS_REG_BASE + 0x0484)
#define G1BUS_FLASH_READ_WAIT           (G1BUS_REG_BASE + 0x0488)
#define G1BUS_FLASH_WRITE_WAIT          (G1BUS_REG_BASE + 0x048C)
#define G1BUS_PIO_READ_WAIT             (G1BUS_REG_BASE + 0x0490)
#define G1BUS_PIO_WRITE_WAIT            (G1BUS_REG_BASE + 0x0494)
#define G1BUS_DMA_READ_WAIT             (G1BUS_REG_BASE + 0x04A0)
#define G1BUS_DMA_WRITE_WAIT            (G1BUS_REG_BASE + 0x04A4)
#define G1BUS_DMA_COUNT                 (G1BUS_REG_BASE + 0x04F8)

#define G1BUS_DMA_PROTECTION            (G1BUS_REG_BASE + 0x04B8)
#define G1BUS_BUS_PROTECTION            (G1BUS_REG_BASE + 0x04E4)
#define G1BUS_BUS_PROTECTION_STATUS     (G1BUS_REG_BASE + 0x04EC)
#define G1BUS_DMA_UNLOCK_CODE           0x8843u
#define G1BUS_DMA_UNLOCK_SYSMEM         (G1BUS_DMA_UNLOCK_CODE << 16 | 0x407Fu)
#define G1BUS_DMA_UNLOCK_ALLMEM         (G1BUS_DMA_UNLOCK_CODE << 16 | 0x007Fu)
#define G1BUS_PROT_PASSED               0x03

#define G1BUS_BIOS_HOD2_DEV_MARK        0xE6FF
#define G1BUS_BIOS_HOLLYSH_MAGIC_OFFSET 0x400
#define G1BUS_BIOS_CHECK_SHORT_BYTES    0x00000400
#define G1BUS_BIOS_CHECK_FULL_BYTES     0x00200000
#define G1BUS_DMA_PROT_PATCH_0          0x0C001C20
#define G1BUS_DMA_PROT_PATCH_1          0x0C0023FC

#define G1BUS_DMA_EVENT_COUNT           3

static inline uint32_t g1bus_read32(uintptr_t reg) {
    return *(volatile uint32_t *)reg;
}

static inline void g1bus_write32(uintptr_t reg, uint32_t value) {
    *(volatile uint32_t *)reg = value;
}

static semaphore_t g1bus_sem = SEM_INITIALIZER(1);
static kthread_t *g1bus_owner;
static int g1bus_depth;
static int g1bus_inited;

static const uint16_t g1bus_dma_events[G1BUS_DMA_EVENT_COUNT] = {
    ASIC_EVT_GD_DMA,
    ASIC_EVT_GD_DMA_OVERRUN,
    ASIC_EVT_GD_DMA_ILLADDR,
};

static const uintptr_t g1bus_dma_patches[] = {
    G1BUS_DMA_PROT_PATCH_0,
    G1BUS_DMA_PROT_PATCH_1,
};

struct g1bus_dma_hnd {
    TAILQ_ENTRY(g1bus_dma_hnd) link;
    int id;
    asic_evt_handler handler;
    void *data;
};

static TAILQ_HEAD(g1bus_dma_list, g1bus_dma_hnd) g1bus_dma_hnds =
    TAILQ_HEAD_INITIALIZER(g1bus_dma_hnds);
static int g1bus_dma_id = 1;

int g1bus_lock(void) {
    kthread_t *self;
    irq_mask_t irq;

    if(irq_inside_int()) {
        return sem_trywait(&g1bus_sem);
    }

    self = thd_get_current();
    irq = irq_disable();

    if(self && g1bus_owner == self) {
        g1bus_depth++;
        irq_restore(irq);
        return 0;
    }

    irq_restore(irq);

    if(sem_wait(&g1bus_sem)) {
        return -1;
    }

    irq = irq_disable();
    g1bus_owner = self;
    g1bus_depth = 1;
    irq_restore(irq);

    return 0;
}

int g1bus_unlock(void) {
    irq_mask_t irq;

    irq = irq_disable();

    if(!irq_inside_int() && g1bus_depth > 1 &&
       g1bus_owner == thd_get_current()) {
        g1bus_depth--;
        irq_restore(irq);
        return 0;
    }

    g1bus_owner = NULL;
    g1bus_depth = 0;
    irq_restore(irq);

    return sem_signal(&g1bus_sem);
}

void g1bus_timing_rom(uint32_t read, uint32_t write) {
    g1bus_write32(G1BUS_ROM_READ_WAIT, read);
    g1bus_write32(G1BUS_ROM_WRITE_WAIT, write);
}

void g1bus_timing_flash(uint32_t read, uint32_t write) {
    g1bus_write32(G1BUS_FLASH_READ_WAIT, read);
    g1bus_write32(G1BUS_FLASH_WRITE_WAIT, write);
}

void g1bus_timing_pio(uint32_t read, uint32_t write) {
    g1bus_write32(G1BUS_PIO_READ_WAIT, read);
    g1bus_write32(G1BUS_PIO_WRITE_WAIT, write);
}

void g1bus_timing_dma(uint32_t read, uint32_t write) {
    g1bus_write32(G1BUS_DMA_READ_WAIT, read);
    g1bus_write32(G1BUS_DMA_WRITE_WAIT, write);
}

static inline void g1bus_dma_cache(const void *buf, size_t bytes, bool to_memory) {
    uintptr_t addr = (uintptr_t)buf;

    if((addr & MEM_AREA_P2_BASE) == MEM_AREA_P2_BASE) {
        return;
    }

    if(to_memory) {
        dcache_inval_range(addr, bytes);
    }
    else {
        dcache_purge_range(addr, bytes);
    }
}

static inline int g1bus_dma_phys(const void *buf, size_t length, uint32_t *phys) {
    if(buf == NULL || length == 0) {
        errno = EINVAL;
        return -1;
    }

    *phys = (uint32_t)((uintptr_t)buf & MEM_AREA_CACHE_MASK);

    if(!__is_aligned(*phys | length, 32)) {
        errno = EFAULT;
        return -1;
    }

    return 0;
}

static inline void g1bus_dma_regs(uint32_t phys, size_t length, bool to_memory) {
    g1bus_write32(G1BUS_DMA_ADDRESS, phys);
    g1bus_write32(G1BUS_DMA_LENGTH, (uint32_t)length);
    g1bus_write32(G1BUS_DMA_DIRECTION, to_memory ? 1 : 0);
    g1bus_write32(G1BUS_DMA_ENABLE, 1);
}

int g1bus_dma_prepare(const void *buf, size_t length, bool to_memory, bool cache) {
    uint32_t phys;

    if(g1bus_dma_phys(buf, length, &phys)) {
        return -1;
    }

    if(cache) {
        g1bus_dma_cache(buf, length, to_memory);
    }

    g1bus_dma_regs(phys, length, to_memory);

    return 0;
}

void g1bus_dma_begin(void) {
    g1bus_write32(G1BUS_DMA_STATUS, 1);
}

int g1bus_dma_start(const void *buf, size_t length, bool to_memory) {
    if(g1bus_dma_in_progress()) {
        errno = EINPROGRESS;
        return -1;
    }
    if(g1bus_dma_prepare(buf, length, to_memory, true)) {
        return -1;
    }
    g1bus_dma_begin();
    return 0;
}

void g1bus_dma_abort(void) {
    g1bus_write32(G1BUS_DMA_ENABLE, 0);
}

bool g1bus_dma_in_progress(void) {
    return g1bus_read32(G1BUS_DMA_STATUS) != 0;
}

size_t g1bus_dma_transferred(void) {
    return g1bus_read32(G1BUS_DMA_COUNT);
}

static int g1bus_dma_unlock_all(void) {
    uint32_t i;
    uint32_t patched = 0;
    size_t flush_size;

    for(i = 0; i < sizeof(g1bus_dma_patches) / sizeof(g1bus_dma_patches[0]); i++) {
        volatile uint32_t *site =
            (volatile uint32_t *)(g1bus_dma_patches[i] | MEM_AREA_P2_BASE);

        if(*site == G1BUS_DMA_UNLOCK_SYSMEM) {
            *site = G1BUS_DMA_UNLOCK_ALLMEM;
            patched++;
        }
    }

    if(patched) {
        flush_size = (g1bus_dma_patches[1] - g1bus_dma_patches[0]) +
                     CACHE_L1_ICACHE_LINESIZE;
        flush_size &= ~(CACHE_L1_ICACHE_LINESIZE - 1);
        icache_sync_range(g1bus_dma_patches[0] | MEM_AREA_P1_BASE, flush_size);
    }

    g1bus_write32(G1BUS_DMA_PROTECTION, G1BUS_DMA_UNLOCK_ALLMEM);
    return (int)patched;
}

static int g1bus_hod2_dev_bios(void) {
    /* Piece of the House of the Dead 2 developer BIOS. */
    return *(volatile uint16_t *)MEM_AREA_P2_BASE == G1BUS_BIOS_HOD2_DEV_MARK;
}

static int g1bus_dreamshell_hollysh_bios(void) {
    /* DreamShell HollySH BIOS has its own code and a mark that identifies it. */
    static const char magic[] = "HOLLYSH";
    const volatile uint8_t *rom =
        (const volatile uint8_t *)(MEM_AREA_P2_BASE + G1BUS_BIOS_HOLLYSH_MAGIC_OFFSET);
    uint32_t i;

    for(i = 0; i < sizeof(magic) - 1; i++) {
        if(rom[i] != (uint8_t)magic[i]) {
            return 0;
        }
    }

    return 1;
}

static void g1bus_security_check(void) {
    volatile uint32_t *bios = (volatile uint32_t *)MEM_AREA_P2_BASE;
    uint32_t words;
    uint32_t i;

    /* Most BIOSes already pass this check. Non-standard cases still
       exist, so reactivation for the different BIOS types is kept here.
    */
    if(g1bus_read32(G1BUS_BUS_PROTECTION_STATUS) == G1BUS_PROT_PASSED) {
        return;
    }

    /* Unlock the Holly G1 bus: send the size of the BIOS region to check
       and then read each word in that range so Holly can verify it.
       Retail BIOS starts with 0xe3ff and is checked over 2MB.
       The HOD2 dev BIOS starts with 0xe6ff and DreamShell's HollySH BIOS
       is marked HOLLYSH at 0x400. Both unlock with the first 1024 bytes.
    */
    if(g1bus_hod2_dev_bios() || g1bus_dreamshell_hollysh_bios()) {
        g1bus_write32(G1BUS_BUS_PROTECTION, G1BUS_BIOS_CHECK_SHORT_BYTES - 1);
        words = G1BUS_BIOS_CHECK_SHORT_BYTES / sizeof(uint32_t);
    }
    else {
        g1bus_write32(G1BUS_BUS_PROTECTION, G1BUS_BIOS_CHECK_FULL_BYTES - 1);
        words = G1BUS_BIOS_CHECK_FULL_BYTES / sizeof(uint32_t);
    }

    for(i = 0; i < words; i++) {
        (void)bios[i];
    }
}

static void g1bus_dma_irq(uint32_t code, void *data) {
    struct g1bus_dma_hnd *hnd;

    (void)data;

    TAILQ_FOREACH(hnd, &g1bus_dma_hnds, link) {
        hnd->handler(code, hnd->data);
    }
}

int g1bus_init(void) {
    uint32_t i;

    if(g1bus_inited) {
        return 0;
    }
    if(g1bus_lock()) {
        return -1;
    }
    g1bus_security_check();
    g1bus_dma_unlock_all();

    for(i = 0; i < G1BUS_DMA_EVENT_COUNT; i++) {
        asic_evt_set_handler(g1bus_dma_events[i], g1bus_dma_irq, NULL);
        asic_evt_enable(g1bus_dma_events[i], ASIC_IRQB);
    }

    g1bus_inited = 1;
    return g1bus_unlock();
}

void g1bus_shutdown(void) {
    struct g1bus_dma_hnd *entry;
    struct g1bus_dma_hnd *next;
    uint32_t i;

    if(!g1bus_inited) {
        return;
    }
    if(g1bus_lock()) {
        return;
    }

    for(i = 0; i < G1BUS_DMA_EVENT_COUNT; i++) {
        asic_evt_disable(g1bus_dma_events[i], ASIC_IRQB);
        asic_evt_remove_handler(g1bus_dma_events[i]);
    }

    entry = TAILQ_FIRST(&g1bus_dma_hnds);

    while(entry != NULL) {
        next = TAILQ_NEXT(entry, link);
        free(entry);
        entry = next;
    }
    TAILQ_INIT(&g1bus_dma_hnds);
    g1bus_inited = 0;
    g1bus_unlock();
}

int g1bus_dma_handler_add(asic_evt_handler handler, void *data) {
    struct g1bus_dma_hnd *entry;

    if(handler == NULL) {
        errno = EINVAL;
        return -1;
    }
    entry = malloc(sizeof(*entry));

    if(entry == NULL) {
        errno = ENOMEM;
        return -1;
    }

    irq_disable_scoped();
    entry->id = g1bus_dma_id++;
    entry->handler = handler;
    entry->data = data;
    TAILQ_INSERT_TAIL(&g1bus_dma_hnds, entry, link);
    return entry->id;
}

int g1bus_dma_handler_remove(int handle) {
    struct g1bus_dma_hnd *entry;

    irq_disable_scoped();
    TAILQ_FOREACH(entry, &g1bus_dma_hnds, link) {
        if(entry->id != handle) {
            continue;
        }

        TAILQ_REMOVE(&g1bus_dma_hnds, entry, link);
        free(entry);
        return 0;
    }
    return -1;
}
