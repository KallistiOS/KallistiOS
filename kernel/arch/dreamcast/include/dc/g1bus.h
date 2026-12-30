/* KallistiOS ##version##

   dc/g1bus.h
   Copyright (C) 2026 Ruslan Rostovtsev
*/

/** \file    dc/g1bus.h
    \brief   G1 bus DMA, timing and locking.
    \ingroup system_g1bus

    Holly's G1 port carries the boot ROM, the flash ROM, the GD-ROM, the
    slave ATA disk used by the G1 ATA driver, the optical communication
    board, the cartridge or (Net)DIMM board and the multiboard system.
    They share one DMA engine, one set of access timings and one lock.
    Each device keeps its own command registers.

    \author Ruslan Rostovtsev
*/

#ifndef __DC_G1BUS_H
#define __DC_G1BUS_H

#include <kos/cdefs.h>
__BEGIN_DECLS

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <dc/asic.h>

/** \defgroup system_g1bus G1 Bus
    \brief                 DMA engine, access timing and the bus lock
    \ingroup               system

    @{
*/

/** \brief   Read the security status and open DMA to the whole root bus.

    The BIOS is checked only when the status has not already passed.
    Takes the G1 DMA completion, overrun, and illegal-address events.

    \retval 0               The bus is ready.
    \retval -1              The lock could not be taken.
*/
int g1bus_init(void);

/** \brief   Release the DMA events taken by \ref g1bus_init.

    Drops registered DMA handlers.
*/
void g1bus_shutdown(void);

/** \brief   Take the bus lock.

    Blocks in a thread. Inside an IRQ it returns without waiting when
    the lock is already held.

    \retval 0               The lock is held.
    \retval -1              The call would wait inside an IRQ.
*/
int g1bus_lock(void);

/** \brief   Release the bus lock.

    \retval 0               On success.
    \retval -1              On failure.
*/
int g1bus_unlock(void);

/** \cond */
static inline void __g1bus_lock_cleanup(bool *held) {
    if(*held)
        g1bus_unlock();
}

#define ___g1bus_lock_scoped(l) \
    bool __g1bus_held_##l __attribute__((cleanup(__g1bus_lock_cleanup))) = \
        (g1bus_lock() == 0)

#define __g1bus_lock_scoped(l) ___g1bus_lock_scoped(l)
/** \endcond */

/** \brief   Hold the bus lock until the enclosing block ends.

    Takes the lock with \ref g1bus_lock and releases it with
    \ref g1bus_unlock. When the lock cannot be taken, the block still
    runs and nothing is released at the end.
*/
#define g1bus_lock_scoped() __g1bus_lock_scoped(__LINE__)

/** \brief   Set system ROM access timing.

    Call this with the bus lock held.

    \param  read            Packed read wait.
    \param  write           Packed write wait.
*/
void g1bus_timing_rom(uint32_t read, uint32_t write);

/** \brief   Set flash ROM access timing.

    Call this with the bus lock held.

    \param  read            Packed read wait.
    \param  write           Packed write wait.
*/
void g1bus_timing_flash(uint32_t read, uint32_t write);

/** \brief   Set G1 PIO access timing.

    Call this with the bus lock held.

    \param  read            Packed read wait.
    \param  write           Packed write wait.
*/
void g1bus_timing_pio(uint32_t read, uint32_t write);

/** \brief   Set G1 DMA access timing.

    Call this with the bus lock held.

    \param  read            Packed read wait.
    \param  write           Packed write wait.
*/
void g1bus_timing_dma(uint32_t read, uint32_t write);

/** \brief   Prepare the engine registers for one transfer.

    Writes address, length, direction, and enable. The start bit is left
    alone. A device that must see its command after the enable uses this,
    then \ref g1bus_dma_begin. When \p cache is true, the data cache is
    prepared first. Address and length must be a multiple of 32 bytes.

    Call this with the bus lock held.

    \param  buf             Buffer the engine will read or write.
    \param  length          Bytes to move.
    \param  to_memory       True to read into memory, false to write to
                            the device.
    \param  cache           True to prepare the data cache.
    \retval 0               The registers were written.
    \retval -1              On failure, setting errno.

    \par    Error Conditions:
    \em     EINVAL - \p buf is NULL or \p length is zero \n
    \em     EFAULT - \p buf or \p length is not cache-line aligned
*/
int g1bus_dma_prepare(const void *buf, size_t length, bool to_memory, bool cache);

/** \brief   Set the start bit. */
void g1bus_dma_begin(void);

/** \brief   Prepare the engine and start it.

    Same checks as \ref g1bus_dma_prepare, then sets start.
    A zero length leaves the engine alone and succeeds.

    Call this with the bus lock held.

    \param  buf             Buffer the engine will read or write.
    \param  length          Bytes to move, or zero.
    \param  to_memory       True to read into memory, false to write to
                            the device.
    \retval 0               The engine was started, or \p length was zero.
    \retval -1              On failure, setting errno.

    \par    Error Conditions:
    \em     EINVAL - \p buf is NULL \n
    \em     EFAULT - \p buf or \p length is not
                     cache-line aligned \n
    \em     EINPROGRESS - a transfer is already active
*/
int g1bus_dma_start(const void *buf, size_t length, bool to_memory);

/** \brief   Stop the DMA engine. */
void g1bus_dma_abort(void);

/** \brief   Check whether a G1 DMA transfer is active.

    \return                 True while the engine is running.
*/
bool g1bus_dma_in_progress(void);

/** \brief   Bytes transferred by the current or last DMA transfer. */
size_t g1bus_dma_transferred(void);

/** \brief   Register a handler for the G1 DMA events.

    ASIC keeps one callback per event. \ref g1bus_init takes completion,
    overrun, and illegal address on \ref ASIC_IRQB. Handlers share one
    list here, the same way vblank shares its IRQ. Every registered
    handler runs for each event and ignores a transfer it did not start.

    \param  handler         Called from the ASIC interrupt.
    \param  data            Pointer passed to \p handler.
    \return                 Handle id on success, or -1 on failure.
                            errno is \c EINVAL or \c ENOMEM.
*/
int g1bus_dma_handler_add(asic_evt_handler handler, void *data);

/** \brief   Remove a handler registered with \ref g1bus_dma_handler_add.

    \param  handle          Id returned by \ref g1bus_dma_handler_add.
    \retval 0               Removed.
    \retval -1              \p handle is not registered.
*/
int g1bus_dma_handler_remove(int handle);

/** @} */

__END_DECLS

#endif /* __DC_G1BUS_H */
