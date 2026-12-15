/* KallistiOS ##version##

   dc/gdrom_direct.h
   Copyright (C) 2026 Joseph Black
*/

#ifndef __DC_GDROM_DIRECT_H
#define __DC_GDROM_DIRECT_H

#include <kos/cdefs.h>
__BEGIN_DECLS

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <dc/cdrom.h>
#include <dc/gaps.h>

/** \brief Byte size of one cooked data sector returned by direct reads. */
#define GDROM_DIRECT_SECTOR_SIZE     2048u

/** \brief Byte size of a complete raw sector (without subchannel data). */
#define GDROM_DIRECT_RAW_SECTOR_SIZE 2352u

/** \brief Maximum sectors in each command of a direct PIO read. */
#define GDROM_DIRECT_PIO_MAX_SECTORS 16u

/** \brief Maximum sectors accepted by one bounded direct DMA diagnostic. */
#define GDROM_DIRECT_DMA_MAX_SECTORS 16u

/** \file    dc/gdrom_direct.h
    \brief   Experimental direct GD-ROM diagnostic access.
    \ingroup gdrom

    These routines use the GD-ROM drive's packet interface directly,
    without submitting a command to the Dreamcast BIOS. Direct access is also
    the default for `/cd`, sector ranges, staged-session constructors, async
    seek, drive status, TOC, typed CDDA status, generic sector reads and runtime
    reinitialization. Applications can select BIOS access explicitly.

    Direct commands share KOS's G1 controller ownership with the BIOS-backed
    GD-ROM and ATA drivers. PIO and DMA have emulator controls, but these APIs
    remain experimental: physical-drive timing, recovery, and GD-media behavior
    still require validation. Changing the default does not establish those
    hardware guarantees.

    "Direct" means no BIOS GD command-server syscall is used for the operation.
    It does not replace the boot ROM's power-on initialization or GD-media
    authorization state; cold-boot drive bring-up is a separate layer.

    If Holly DMA cannot be stopped within bounded cleanup, the system halts
    without returning or releasing the destination; manual reset is required.
    Ordinary errors/timeouts still return once DMA is inactive.

    A supplied timeout bounds the primary command or sequence. Mandatory
    cleanup has its own fixed bound: a stranded command may require SPI soft
    reset, and CHECK acknowledgement may require `REQ_ERROR`, before G1 can be
    released safely. A failing call can therefore return after the primary
    deadline while completing that bounded recovery work.

    @{
*/

/** \brief Direct packet-transport phase reached by a diagnostic command. */
typedef enum gdrom_direct_phase {
    GDROM_DIRECT_PHASE_NONE = 0,
    GDROM_DIRECT_PHASE_WAIT_IDLE,
    GDROM_DIRECT_PHASE_WAIT_PACKET,
    GDROM_DIRECT_PHASE_DATA_IN,
    GDROM_DIRECT_PHASE_WAIT_DMA,
    GDROM_DIRECT_PHASE_COMPLETE,
    GDROM_DIRECT_PHASE_DATA_OUT
} gdrom_direct_phase_t;

/** \brief Packet command most recently attempted by a readiness probe. */
typedef enum gdrom_direct_probe_command {
    GDROM_DIRECT_PROBE_NONE = 0,
    GDROM_DIRECT_PROBE_TEST_UNIT,
    GDROM_DIRECT_PROBE_REQ_ERROR,
    GDROM_DIRECT_PROBE_REQ_STAT
} gdrom_direct_probe_command_t;

/** \brief Sector format requested by a direct read.
    Raw sectors are supported by synchronous/queued PIO and even-count DMA reads.
    Ranges and staged sessions still require a cooked format.
*/
typedef enum gdrom_direct_sector_type {
    GDROM_DIRECT_SECTOR_MODE1 = 0,
    GDROM_DIRECT_SECTOR_MODE2_FORM1,
    GDROM_DIRECT_SECTOR_RAW2352
} gdrom_direct_sector_type_t;

/** \brief SPI CD-ROM data-rate selection used by the direct mode page. */
typedef enum gdrom_direct_speed {
    GDROM_DIRECT_SPEED_MAXIMUM  = 0,
    GDROM_DIRECT_SPEED_STANDARD = 1,
    GDROM_DIRECT_SPEED_2X       = 2,
    GDROM_DIRECT_SPEED_4X       = 3,
    GDROM_DIRECT_SPEED_6X       = 4,
    GDROM_DIRECT_SPEED_8X       = 5,
    GDROM_DIRECT_SPEED_10X      = 6,
    GDROM_DIRECT_SPEED_12X      = 7
} gdrom_direct_speed_t;

/** \brief Writable fields of the direct SPI hardware-information page. */
typedef struct gdrom_direct_mode_settings {
    gdrom_direct_speed_t speed; /**< \brief Requested data-read rate. */
    uint16_t standby_seconds;   /**< \brief Pause-to-standby delay; zero disables. */
    bool read_continuous;       /**< \brief Prefer continuity over error recovery. */
    bool ecc_retry;             /**< \brief Retry an ECC processing error. */
    bool read_retry;            /**< \brief Enable ordinary sector-read retry. */
    bool form2_retry;           /**< \brief Enable Mode-2 Form-2 retry. */
    uint8_t read_retry_count;   /**< \brief Same-sector retry count. */
} gdrom_direct_mode_settings_t;

/** \brief Complete decoded 32-byte direct SPI hardware-information page. */
typedef struct gdrom_direct_mode {
    gdrom_direct_mode_settings_t settings; /**< \brief Current writable fields. */
    char drive_information[9]; /**< \brief Eight-byte drive name plus terminator. */
    char system_version[9];    /**< \brief Eight-byte firmware version plus terminator. */
    char system_date[7];       /**< \brief Six-byte firmware date plus terminator. */
} gdrom_direct_mode_t;

/** \brief Low-level observations from a direct SPI transaction. */
typedef struct gdrom_direct_result {
    gdrom_direct_phase_t phase; /**< \brief Last transport phase reached. */
    uint8_t ata_status;         /**< \brief Final/most recent ATA status. */
    uint8_t ata_error;          /**< \brief ATA error register on CHECK. */
    uint8_t interrupt_reason;   /**< \brief Most recent CoD/IO value. */
    uint16_t device_byte_count; /**< \brief Most recent PIO group size. */
    size_t transferred;         /**< \brief PIO bytes transferred in either direction. */
    uint32_t dma_event;         /**< \brief Holly DMA completion/error event. */
    uint32_t dma_current_address; /**< \brief Final `SB_GDSTARD` value. */
    size_t dma_transferred;     /**< \brief Final `SB_GDLEND` value. */
    bool command_event;         /**< \brief Drive command INTRQ was observed. */
    bool dma_event_seen;        /**< \brief A Holly GD-DMA event was observed. */
    bool recovery_attempted;    /**< \brief SPI soft reset was required. */
    bool recovery_succeeded;    /**< \brief SPI soft reset restored the drive. */
    bool sense_valid;           /**< \brief CHECK sense was captured atomically. */
    cdrom_sense_t sense;        /**< \brief Sense captured before releasing G1. */
    uint32_t command_specific_information; /**< \brief CHECK command detail. */
} gdrom_direct_result_t;

/** \brief Typed ten-byte response from the SPI REQ_STAT command. */
typedef struct gdrom_direct_status {
    cd_stat_t status;
    cd_disc_types_t disc_type;
    uint8_t repeat_count;
    uint8_t control;
    uint8_t adr;
    uint8_t track;
    uint8_t index;
    uint32_t fad;
    uint8_t max_read_retries;
} gdrom_direct_status_t;

/** \brief Typed ten-byte response from the SPI REQ_ERROR command. */
typedef struct gdrom_direct_error {
    cdrom_sense_t sense;    /**< \brief Drive sense key, ASC, and ASCQ. */
    uint32_t command_specific_information; /**< \brief SPI bytes 4 through 7. */
} gdrom_direct_error_t;

/** \brief Typed six-byte response from the SPI REQ_SES command. */
typedef struct gdrom_direct_session {
    cd_stat_t status;          /**< \brief Drive state returned with the data. */
    uint8_t requested_session; /**< \brief Session number supplied to REQ_SES. */
    uint8_t session_count;     /**< \brief Total sessions when request was zero. */
    uint8_t first_track;       /**< \brief First track of a nonzero session. */
    uint32_t fad;              /**< \brief Lead-out (zero) or session start FAD. */
} gdrom_direct_session_t;

/** \brief Results from a bounded direct-drive readiness probe.

    The probe distinguishes transport failure from a diagnosed drive state.
    A successful function return means the sequence completed and `result`
    describes the drive outcome; it does not require readable media.
*/
typedef struct gdrom_direct_probe_result {
    gdrom_direct_status_t status; /**< \brief Last decoded drive status. */
    gdrom_direct_error_t error;   /**< \brief Last decoded CHECK details. */
    gdrom_direct_result_t test_unit_transport; /**< \brief TEST_UNIT trace. */
    gdrom_direct_result_t status_transport; /**< \brief Last REQ_STAT trace. */
    gdrom_direct_result_t error_transport; /**< \brief Last REQ_ERROR trace. */
    int result;                 /**< \brief Stable KOS `ERR_*` result. */
    gdrom_direct_probe_command_t last_command; /**< \brief Last attempted command. */
    uint8_t status_requests;    /**< \brief Number of REQ_STAT commands. */
    uint8_t error_requests;     /**< \brief Number of REQ_ERROR commands. */
    bool status_valid;          /**< \brief Status response was decoded. */
    bool error_valid;           /**< \brief Error response was decoded. */
} gdrom_direct_probe_result_t;

/** \brief Result of a post-boot direct-drive reinitialization sequence. */
typedef struct gdrom_direct_reinit_result {
    gdrom_direct_result_t reset_transport; /**< \brief SPI soft-reset trace. */
    gdrom_direct_probe_result_t probe; /**< \brief Post-reset readiness/state. */
} gdrom_direct_reinit_result_t;

/** \brief Results from the controlled direct-DMA recovery diagnostic.

    The diagnostic deliberately aborts one DMA immediately after start, proves
    that direct PIO remains usable, requests one DMA with a protection window
    that excludes its otherwise-valid destination, and finally proves that a
    normal direct DMA still succeeds. It never accepts a caller-selected bad
    address.
*/
typedef struct gdrom_direct_dma_diagnostic {
    gdrom_direct_result_t abort_transport; /**< \brief Forced-abort trace. */
    gdrom_direct_result_t post_abort_transport; /**< \brief PIO reuse trace. */
    gdrom_direct_result_t protection_transport; /**< \brief Fault trace. */
    gdrom_direct_result_t final_transport; /**< \brief Final DMA reuse trace. */
    int abort_error;              /**< \brief Expected `ECANCELED`. */
    int protection_error;         /**< \brief Expected protection failure. */
    bool abort_reuse_succeeded;   /**< \brief PIO worked after abort. */
    bool protection_fault_observed; /**< \brief Holly rejected the window. */
    bool final_read_succeeded;    /**< \brief DMA worked after both tests. */
} gdrom_direct_dma_diagnostic_t;

/** \brief Issue the direct, non-data TEST_UNIT packet.

    A CHECK response is reported as EIO and preserved in result. This can be
    expected when no readable medium is present; it still proves that the
    packet transport reached the drive.

    \param  timeout     Required nonzero whole-operation timeout in milliseconds.
    \param  result      Optional low-level diagnostic observations.
    \retval 0           Command completed without CHECK.
    \retval -1          Failure, with errno set.
*/
int gdrom_direct_test_unit(uint32_t timeout, gdrom_direct_result_t *result);

/** \brief Read and decode the current direct-drive error details.

    REQ_ERROR acknowledges the current sense condition in the drive. When a
    result object is supplied, normal direct operations capture CHECK sense
    atomically in that object's `sense` fields before releasing G1. This
    standalone entry point is for explicit diagnostics and commands that did
    not retain such a result; do not issue it speculatively between unrelated
    commands.

    \param  error       Output for the decoded error response.
    \param  timeout     Required nonzero whole-operation timeout in milliseconds.
    \param  result      Optional low-level diagnostic observations.
    \retval 0           Error details were read and decoded.
    \retval -1          Transport or protocol failure, with errno set.
*/
int gdrom_direct_get_error(gdrom_direct_error_t *error, uint32_t timeout,
                           gdrom_direct_result_t *result);

/** \brief Read and decode drive state with a direct SPI REQ_STAT packet.

    This is the primary safe transport probe: it does not seek, spin up, read
    sectors, alter mode settings, or replace the BIOS-backed driver.

    If a complete ten-byte payload is followed by CHECK, `status` is still
    populated and the function returns -1 with errno set to `EIO`. The
    transport trace makes that case distinguishable from a partial response.

    \param  status      Output for the decoded drive state.
    \param  timeout     Required nonzero whole-operation timeout in milliseconds.
    \param  result      Optional low-level diagnostic observations.
    \retval 0           Status was read and decoded.
    \retval -1          Failure, with errno set.
*/
int gdrom_direct_get_status(gdrom_direct_status_t *status, uint32_t timeout,
                            gdrom_direct_result_t *result);

/** \brief Read and decode the direct drive's SPI hardware-information page.

    This is distinct from \ref cdrom_change_datatype, which controls the
    logical sector layout returned by the BIOS command server. The optional
    speed values are reported exactly as supplied by the drive; unsupported
    selections may be rejected by the device.
*/
int gdrom_direct_get_mode(gdrom_direct_mode_t *mode, uint32_t timeout,
                          gdrom_direct_result_t *result);

/** \brief Queue a direct SPI hardware-information query.

    `mode` and optional `result` must remain valid until the request becomes
    terminal. The returned request uses `CD_CMD_REQ_MODE` and the common KOS
    cancellation, wait, callback, and destruction rules.
*/
cdrom_request_t *gdrom_direct_get_mode_async(
    gdrom_direct_mode_t *mode, uint32_t timeout,
    gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Replace all writable direct SPI hardware-information fields.

    KOS first reads the current 32-byte page, then sends only its writable byte
    range (bytes 2-9).
    Read-only drive identification, firmware version, and date bytes are never
    written. The sequence owns G1 continuously so no other drive command can
    interleave between the read and update.
*/
int gdrom_direct_set_mode(const gdrom_direct_mode_settings_t *settings,
                          uint32_t timeout,
                          gdrom_direct_result_t *result);

/** \brief Queue a direct SPI hardware-information update.

    The settings are copied into the request. Optional `result` must remain
    valid until terminal state. The request reports `CD_CMD_SET_MODE`.
*/
cdrom_request_t *gdrom_direct_set_mode_async(
    const gdrom_direct_mode_settings_t *settings, uint32_t timeout,
    gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Move the GD-ROM pickup to an absolute frame through direct SPI.

    This issues the non-data `CD_SEEK` packet with FAD addressing. It is a
    positioning hint for a later read and does not transfer data.

    \param  fad          Destination absolute frame address, at least 150.
    \param  timeout      Required nonzero command timeout in milliseconds.
    \param  result       Optional direct transport and CHECK-sense result.
    \retval 0            The drive accepted and completed the seek.
    \retval -1           Failure, with errno set.
*/
int gdrom_direct_seek(uint32_t fad, uint32_t timeout,
                      gdrom_direct_result_t *result);

/** \brief Queue a pickup seek through the direct SPI transport.

    The returned \ref cdrom_request_t uses the common KOS queue, terminal
    states, cancellation, callback, wait, and destruction rules and identifies
    `CDROM_REQUEST_BACKEND_DIRECT`. In-flight cancellation enters bounded SPI
    command recovery before the request becomes terminal.

    `result`, when non-NULL, is populated if execution starts and must remain
    valid until the request becomes terminal. A request cancelled while still
    queued leaves it untouched.

    \param  fad           Destination absolute frame address, at least 150.
    \param  timeout       Required nonzero command timeout in milliseconds.
    \param  result        Optional direct transport result at terminal state.
    \param  callback      Optional common request completion callback.
    \param  callback_data User data passed to the callback.

    \return               A queued request, or `NULL` with errno set.
*/
cdrom_request_t *gdrom_direct_seek_async(
    uint32_t fad, uint32_t timeout, gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Perform a bounded TEST_UNIT/error/status direct-drive probe.

    The sequence acknowledges CHECK with REQ_ERROR and retries REQ_STAT once.
    Primary probe commands share one timeout deadline; mandatory CHECK
    acknowledgement uses the separate bounded cleanup rule described for this
    header. `result->result` reports `ERR_NO_DISC`, `ERR_DISC_CHG`, and other
    diagnosed drive states while the function itself returns success when the
    direct transport completed.

    \param  result      Complete probe outputs and per-command traces.
    \param  timeout     Required nonzero whole-sequence timeout in milliseconds.
    \retval 0           Probe completed; inspect `result->result` and status.
    \retval -1          Transport/protocol failure, with errno set.
*/
int gdrom_direct_probe(gdrom_direct_probe_result_t *result, uint32_t timeout);

/** \brief Reinitialize the already boot-authorized drive without BIOS calls.

    This performs the SPI-defined 08h soft reset, then a bounded direct
    readiness/error/status probe which acknowledges the expected post-reset
    unit-attention condition. It restores the drive's default mode
    parameters and leaves the resulting media state in `result->probe`.

    This is post-boot transport reinitialization. It does not perform the boot
    ROM's power-on hardware sequence, GD security/license authorization, or an
    ISO9660 mount, and it must not be presented as cold-boot drive bring-up.

    A successful return means the reset and probe sequence completed; inspect
    `result->probe.result` for `ERR_NO_DISC`, `ERR_DISC_CHG`, or another
    diagnosed media state.
*/
int gdrom_direct_reinitialize(gdrom_direct_reinit_result_t *result,
                              uint32_t timeout);

/** \brief Queue a post-boot direct-drive reinitialization sequence.

    `result` must remain valid until the request becomes terminal. The request
    reports `CD_CMD_INIT` and follows the common cancellation, wait,
    callback, and destruction rules.
*/
cdrom_request_t *gdrom_direct_reinitialize_async(
    gdrom_direct_reinit_result_t *result, uint32_t timeout,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Read a disc table of contents through direct SPI GET_TOC.

    The 408-byte SPI response is decoded into KOS's existing \ref cd_toc_t.
    Existing `TOC_*` accessors and \ref cdrom_locate_data_track therefore work
    identically for BIOS-backed and direct TOCs.

    The explicit area argument preserves the existing KOS TOC-query API.
    Querying metadata does not imply support for high-density GD-ROM data
    reads. Filesystem mounting and examples select the low-density area only.

    \param  toc          Output for all 99 track slots, first/last, and lead-out.
    \param  high_density False for the single-density area, true for GD high density.
    \param  timeout      Required nonzero whole-operation timeout in milliseconds.
    \param  result       Optional low-level diagnostic observations.
    \retval 0            Complete TOC was read and decoded.
    \retval -1           Transport or protocol failure, with errno set.
*/
int gdrom_direct_read_toc(cd_toc_t *toc, bool high_density,
                          uint32_t timeout, gdrom_direct_result_t *result);

/** \brief Read subcode through a direct SPI GET_SCD command.

    `which` and the returned byte layout are the same KOS contract as
    \ref cdrom_get_subcode. The direct command requests exactly `buflen`
    bytes and succeeds only when that complete response was transferred.

    \param buffer       Destination for the raw subcode response.
    \param buflen       Required byte count from 1 through 65535.
    \param which        Raw, Q-channel, media-catalog, or ISRC format.
    \param timeout      Required nonzero command timeout in milliseconds.
    \param result       Optional direct transport and CHECK-sense result.
    \retval 0           The requested response was transferred completely.
    \retval -1          Failure, with errno set.
*/
int gdrom_direct_get_subcode(
    void *buffer, size_t buflen, cd_sub_type_t which, uint32_t timeout,
    gdrom_direct_result_t *result);

/** \brief Read typed CDDA playback state through direct SPI.

    This is the direct counterpart to \ref cdrom_cdda_get_status and fills the
    same transport-independent KOS structure from the 14-byte Q-channel
    response.
*/
int gdrom_direct_cdda_get_status(
    cdrom_cdda_status_t *status, uint32_t timeout,
    gdrom_direct_result_t *result);

/** \brief Queue a typed direct CDDA playback-state query.

    `status` and optional `result` must remain valid until the returned request
    becomes terminal. Both are populated before successful terminal status is
    published. A request cancelled while queued leaves them untouched.
*/
cdrom_request_t *gdrom_direct_cdda_get_status_async(
    cdrom_cdda_status_t *status, uint32_t timeout,
    gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Start CDDA playback through direct SPI.

    `mode` accepts the existing `CDDA_TRACKS` and `CDDA_SECTORS` values. Sector
    mode sends `start` and `end` as FADs directly. Track mode resolves the
    inclusive range through the low-density TOC only while retaining G1
    ownership through TOC lookup and playback. Missing tracks return `ENOENT`;
    there is no high-density fallback. `loops` is 0 through 15, where 15 is
    endless. An `end` FAD of zero means play to lead-out.
*/
int gdrom_direct_cdda_play(
    uint32_t start, uint32_t end, uint32_t loops, int mode,
    uint32_t timeout, gdrom_direct_result_t *result);

/** \brief Queue direct CDDA playback with the common KOS request lifecycle.

    The returned request reports the corresponding play command and
    `CDROM_REQUEST_BACKEND_DIRECT`. Its optional `result` must remain valid
    until terminal state.
*/
cdrom_request_t *gdrom_direct_cdda_play_async(
    uint32_t start, uint32_t end, uint32_t loops, int mode,
    uint32_t timeout, gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Pause current CDDA playback through direct SPI CD_SEEK. */
int gdrom_direct_cdda_pause(uint32_t timeout,
                            gdrom_direct_result_t *result);

/** \brief Queue a direct CDDA pause request. */
cdrom_request_t *gdrom_direct_cdda_pause_async(
    uint32_t timeout, gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Resume the existing CDDA range through direct SPI CD_PLAY.

    The range and repeat mode established by the preceding play command are
    retained. The firmware resume operation has no effective repeat update, so
    this API does not expose a misleading argument.
*/
int gdrom_direct_cdda_resume(uint32_t timeout,
                             gdrom_direct_result_t *result);

/** \brief Queue a direct CDDA resume request. */
cdrom_request_t *gdrom_direct_cdda_resume_async(
    uint32_t timeout, gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Stop CDDA playback and return the pickup home through direct SPI. */
int gdrom_direct_cdda_stop(uint32_t timeout,
                           gdrom_direct_result_t *result);

/** \brief Queue a direct CDDA stop request. */
cdrom_request_t *gdrom_direct_cdda_stop_async(
    uint32_t timeout, gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Start direct CDDA scan playback.

    `reverse` selects fast-reverse instead of fast-forward. The raw SPI `speed`
    selects 2x for 0-2, 5x for 3-5, 9x for 6-9, and 16x for 10-255.
*/
int gdrom_direct_cdda_scan(bool reverse, uint8_t speed, uint32_t timeout,
                           gdrom_direct_result_t *result);

/** \brief Queue direct CDDA scan playback. */
cdrom_request_t *gdrom_direct_cdda_scan_async(
    bool reverse, uint8_t speed, uint32_t timeout,
    gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Read direct SPI session geometry.

    Session zero reports `session_count` and the final lead-out FAD. A request
    from one through 99 reports `first_track` and that session's starting FAD.
    The unused count/track field is set to zero.

    \param  session      Session zero (summary), or a session from 1 through 99.
    \param  info         Output for decoded status and geometry.
    \param  timeout      Required nonzero whole-operation timeout in milliseconds.
    \param  result       Optional low-level diagnostic observations.
    \retval 0            Session data was read and decoded.
    \retval -1           Transport or protocol failure, with errno set.
*/
int gdrom_direct_get_session(uint8_t session,
                             gdrom_direct_session_t *info,
                             uint32_t timeout,
                             gdrom_direct_result_t *result);

/** \brief Open a bounded sector range on the direct transport.

    This is the direct SPI constructor for the common
    \ref cdrom_sector_range_t interface. Opening allocates only KOS
    bookkeeping and does not access the drive or BIOS command server. Reads,
    preseek, and staged streaming retain the supplied exact cooked-sector type.

    \param start_fad       First absolute frame address, at least 150.
    \param sector_count    Required nonzero number of sectors.
    \param sector_type     Mode-1 or Mode-2 Form-1 cooked sectors.
    \return                A new range, or `NULL` with errno set.
*/
cdrom_sector_range_t *gdrom_direct_sector_range_open(
    uint32_t start_fad, size_t sector_count,
    gdrom_direct_sector_type_t sector_type);

/** \brief Read cooked or raw sectors through the direct PIO transport.

    This experimental operation issues bounded SPI `CD_READ` commands without the
    BIOS command server. Cooked formats request the data field and verify
    Mode-1 or Mode-2 Form-1, transferring 2048 bytes per sector. RAW2352
    requests the complete 2352-byte sector without a sector-type constraint;
    it does not include subchannel data or reinterpret audio sample bytes.
    This selection is per call, independent of the BIOS sector-mode setting.

    Larger reads are split into commands of at most sixteen sectors. This
    bounds continuous G1 ownership and keeps each command within the 16-bit
    PIO byte-count limit. The whole read shares one deadline; bounded transport
    recovery can take additional time after a failure. G1 is released between
    commands, so this is not an atomic operation against other disc users or
    media/control changes. No allocation, DMA, or BIOS fallback is performed.

    The complete FAD span and destination arithmetic are validated before any
    I/O. On error, previously transferred bytes remain in the destination and
    no later command is issued. `result->transferred` accumulates bytes across
    commands (including drained excess on a protocol error, saturating at
    SIZE_MAX); other result fields describe the last command attempted.

    \param  buffer       Destination aligned to at least two bytes, with space
                         for sectors * 2048 (cooked) or sectors * 2352 (raw).
    \param  fad          First absolute frame address; must be at least 150.
    \param  sectors      Nonzero count fitting the 24-bit FAD span and buffer.
    \param  sector_type  Cooked Mode-1/Mode-2 Form-1, or RAW2352.
    \param  timeout      Required nonzero whole-operation timeout in milliseconds.
    \param  result       Optional low-level diagnostic observations.
    \retval 0            Every requested sector was transferred.
    \retval -1           Failure, with errno set. On drive CHECK, `result`
                         contains atomically captured sense when non-NULL.

    A command stranded by timeout is recovered with the SPI `08h` soft reset.
    If recovery fails, shared G1 access fails closed until reboot.
*/
int gdrom_direct_read_sectors(void *buffer, uint32_t fad, size_t sectors,
                              gdrom_direct_sector_type_t sector_type,
                              uint32_t timeout,
                              gdrom_direct_result_t *result);

/** \brief Explicitly queue a direct PIO read, including odd raw sector counts.

    Uses the same two-byte buffer alignment, explicit format, whole-range
    validation, bounded commands, and cumulative transport diagnostics as
    \ref gdrom_direct_read_sectors. Format and byte counts are copied at
    submission, independently of BIOS sector-mode changes. No DMA, extra-sector
    read, payload staging, or BIOS fallback is used. The normal request object
    and its copied metadata are allocated by the common request layer.

    The timeout starts at execution, excluding initial queue residence, and
    covers the complete read. G1 is released between commands, but this PIO
    executor occupies the request worker until completion; unlike DMA chains,
    it does not requeue between commands. Cancellation is checked at transport
    polling points and performs bounded recovery if a command is active.

    Request progress is updated after each command attempt and counts only
    bytes copied to the destination; the transport trace also counts excess
    bytes drained on a protocol error. Both may contain partial progress on
    failure. The destination and optional result must remain valid until the
    request is terminal. Cancellation before execution leaves result untouched.

    \param buffer         Two-byte-aligned writable destination for all sectors.
    \param fad            First absolute frame address, at least 150.
    \param sectors        Nonzero count fitting the FAD and destination span.
    \param sector_type    Mode-1, Mode-2 Form-1, or complete RAW2352 sectors.
    \param timeout        Required nonzero execution timeout in milliseconds.
    \param result         Optional cumulative direct transport observations.
    \param callback       Optional callback using normal request lifecycle rules.
    \param callback_data  User data supplied to the callback.
    \return Request handle, or NULL with errno set on admission failure.
*/
cdrom_request_t *gdrom_direct_read_sectors_pio_async(
    void *buffer, uint32_t fad, size_t sectors,
    gdrom_direct_sector_type_t sector_type, uint32_t timeout,
    gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Read cooked or raw sectors through the direct Holly GD-DMA transport.

    This experimental operation does not use the BIOS command server. The
    destination must be 32-byte aligned system RAM or PVR RAM. Success requires
    both the drive command INTRQ and the Holly DMA-complete event; neither
    interrupt by itself publishes the buffer.

    RAW2352 requires an even sector count, so the exact transfer length is a
    multiple of 32 bytes. No padding, extra sector read, temporary allocation,
    or PIO fallback is performed. The destination must hold sectors * 2352
    bytes for raw reads, or sectors * 2048 for cooked reads. Format selection
    is per call and does not inherit the BIOS sector mode. Odd raw counts may
    instead be read explicitly with \ref gdrom_direct_read_sectors.

    Larger reads use commands of at most sixteen sectors, releasing G1 between
    commands. The entire read shares one absolute deadline, including G1 waits
    and time between commands; bounded recovery may take additional time.
    The full destination and FAD span are validated before I/O. This does not
    allocate a request or staging buffer and is not atomic against other disc
    users or media/control changes. On failure, no later command is issued.
    `result->transferred` is cumulative, including partial progress on error;
    the remaining diagnostic fields describe the last command attempted (so
    `dma_transferred` is per-command, not the whole-read byte count).

    Cacheable system-RAM destinations are invalidated immediately before DMA
    and again after the engine becomes inactive. PVR RAM does not receive data
    cache maintenance. With the MMU enabled, destinations must use a direct
    P1 or P2 alias; translated P0/P3 mappings are rejected. The transport
    explicitly selects
    multiword-DMA mode 2 in both the drive and Holly. A timeout disables DMA,
    waits for it to stop, and performs a bounded SPI soft-reset recovery before
    G1 ownership is released. If either engine cannot be made reusable, shared
    G1 access fails closed until reboot.

    \warning The caller must exclude rendering, texture upload, or another DMA
             operation that touches the selected PVR RAM range.

    \param  buffer       Destination aligned to 32 bytes in system or PVR RAM.
    \param  fad          First absolute frame address; must be at least 150.
    \param  sectors      Nonzero count fitting the FAD/destination span;
                         raw counts must be even.
    \param  sector_type  Mode-1/Mode-2 Form-1, or RAW2352 with an even count.
    \param  timeout      Required nonzero whole-operation timeout in milliseconds.
    \param  result       Optional low-level command and DMA observations.
    \retval 0            Both command and DMA completed successfully.
    \retval -1           Failure, with errno set.
*/
int gdrom_direct_read_sectors_dma(
    void *buffer, uint32_t fad, size_t sectors,
    gdrom_direct_sector_type_t sector_type, uint32_t timeout,
    gdrom_direct_result_t *result);

/** \brief Allocate an unpublished retail sound-RAM block and load it from disc.

    Direct G1 DMA into the block; no main-RAM staging or BIOS fallback.
    Uses an initialized normal sound allocator and returns its 32-byte-aligned
    offset in *sound_offset only on success. The caller then owns the block:
    use snd_mem_free() after all later users have retired. No playback is
    started. On error the output offset is unchanged and no allocation is
    transferred, even if the optional transport result reports partial DMA.

    Loading phase only, from an IRQ-enabled thread. Exclude allocator/sound
    reset and shutdown, out-of-band G1/G2 access (including debug/NMI),
    nonstandard DMAC initiators and services requiring bounded IRQ latency.
    An active watchdog, armed G2 DMA or busy FIFOs can cause EBUSY. The
    operation can mask IRQs for up to the transfer deadline (1..500 ms) plus
    a 100 ms drain; failure to retire is a nonreturning hardware fault.
    Command recovery may take additional time outside the mask. Normal
    G1 serialization and single-deadline segmentation apply. FAD and sector
    formats are as for gdrom_direct_read_sectors_dma(); raw counts must be even.

    \retval 0  The entire allocation is loaded and its sound offset returned.
    \retval -1 Failure, errno set; no allocation is published.
*/
int gdrom_direct_load_aica(uint32_t *sound_offset, uint32_t fad, size_t sectors,
                           gdrom_direct_sector_type_t sector_type,
                           uint32_t timeout, gdrom_direct_result_t *result);

/** \brief Opaque identity of an unpublished GD-to-AICA allocation.

    Zero is invalid. Copying the token does not create another reservation.
    Coordinate shared use and allow synchronous calls to finish before
    destroying their thread or unloading their code.
*/
typedef uint64_t gdrom_direct_aica_reservation_t;

/** \brief Reserve an unpublished retail wave-RAM span for direct loading.

    Call from an IRQ-enabled thread with the normal sound allocator initialized.
    Choose an exact nonzero multiple of 32 bytes that can be filled by the
    intended whole-sector transfers. On success, *reservation receives a
    nonzero token. On failure, it remains unchanged.

    A live reservation blocks checked pool, sound and SPU reconfiguration.
    Adopt or discard every token before orderly shutdown or exec. On the
    normal exit path, cleanup in an atexit callback is too late.

    \retval 0  Reservation created.
    \retval -1 Failure, with errno set.
*/
int gdrom_direct_aica_reserve(size_t bytes,
                             gdrom_direct_aica_reservation_t *reservation);

/** \brief Fill the next contiguous part of a reservation using direct G1 DMA.

    Write whole sectors from fad at exactly the current loaded prefix.
    The entire extent must fit the reservation. Only one fill can own the
    writer at a time. Keep the disc and source mapping stable across fills
    and retries. Use the synchronous IRQ-enabled loading phase, deadline
    (1..500 ms per fill), and cooperative access restrictions described
    for gdrom_direct_load_aica(). Raw sector counts must be even.

    Only exact retired success advances the prefix. A retired failure may
    have written part of the requested span. Retry from the old prefix or
    discard the reservation. A faulted drive may require recovery before
    another transfer. Optional result diagnostics may report bytes that
    were written but did not advance the prefix. Unretired hardware takes
    the existing nonreturning fault path.

    \retval 0  The entire fill retired and advanced the prefix.
    \retval -1 Failure, with errno set.
*/
int gdrom_direct_aica_fill(gdrom_direct_aica_reservation_t reservation,
                          size_t byte_offset, uint32_t fad, size_t sectors,
                          gdrom_direct_sector_type_t sector_type,
                          uint32_t timeout, gdrom_direct_result_t *result);

/** \brief Publish a fully filled reservation as an ordinary sound allocation.

    Call from an IRQ-enabled thread. On success, invalidates the token and
    writes the allocator offset to *sound_offset. Establish ordinary sound
    lifecycle ownership before adopting, and free with snd_mem_free() after
    all users retire. On failure, *sound_offset remains unchanged.

    \retval 0  The complete allocation was transferred to the caller.
    \retval -1 Failure, with errno set.
*/
int gdrom_direct_aica_adopt(gdrom_direct_aica_reservation_t reservation,
                           uint32_t *sound_offset);

/** \brief Release an unpublished reservation and invalidate its token.

    Call from an IRQ-enabled thread. A currently running fill causes EBUSY.

    \retval 0  The reservation was released.
    \retval -1 Failure, with errno set.
*/
int gdrom_direct_aica_discard(gdrom_direct_aica_reservation_t reservation);

/** \brief Queue a cooked or raw read through the direct GD-DMA transport.

    This is the asynchronous form of the experimental direct DMA operation.
    Reads larger than sixteen sectors are split into bounded DMA commands and
    requeued at the tail between commands, releasing G1 for other users. The
    timeout covers the chain from its first execution, including intervening
    queue time; initial queue residence is not charged to it. Bounded recovery
    can take additional time after a transport failure.
    It returns a normal \ref cdrom_request_t and therefore uses the common KOS
    request queue, progress, cancellation, timeout, wait, callback, and destroy
    rules. The request status identifies
    `CDROM_REQUEST_BACKEND_DIRECT`; its BIOS response/detail fields are not a
    direct-drive result. `result`, when non-NULL, is populated if the direct
    transport starts and must remain valid until the request becomes terminal.
    Cancellation before the first command leaves that object untouched.
    For a chain, this trace describes the last hardware command executed; use
    request status for cumulative progress and the final outcome.

    Cancellation wakes the sleeping direct-DMA owner and runs the same bounded
    Holly stop and SPI soft-reset recovery as the synchronous operation.
    Format and exact byte count are captured at submission. Raw reads require
    an even sector count, with the same buffer contract as the synchronous API.
    Large-read admission checks the complete destination and FAD span. Chaining
    allocates one small metadata record, not a payload/staging buffer, and
    releases it before terminal publication on success, failure, or cancellation.
    No later segment is sent after failure. Odd raw counts remain invalid;
    there is no implicit PIO tail, extra-sector read, or BIOS fallback.

    \param  buffer        Destination aligned to 32 bytes in system or PVR RAM.
    \param  fad           First absolute frame address; must be at least 150.
    \param  sectors       Nonzero count fitting the FAD/destination span;
                          raw counts must be even.
    \param  sector_type   Mode-1/Mode-2 Form-1, or RAW2352 with an even count.
    \param  timeout       Required nonzero operation timeout in milliseconds.
    \param  result        Optional direct transport result, valid at terminal state.
    \param  callback      Optional common request completion callback.
    \param  callback_data User data passed to the callback.

    \return               A queued request, or `NULL` with errno set.
*/
cdrom_request_t *gdrom_direct_read_sectors_dma_async(
    void *buffer, uint32_t fad, size_t sectors,
    gdrom_direct_sector_type_t sector_type, uint32_t timeout,
    gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Read cooked or even-count raw sectors into leased GAPS SRAM.

    The lease is pinned for the complete GD-DMA operation, so it cannot be
    released or reused while Holly writes it. The destination is the byte
    range beginning at `offset` within the lease. This operation is intended
    as the first, serialized leg of a staging pipeline; start a G2-DMA read
    from the SRAM only after this call has completed.

    The bridge must be initialized and the lease must cover the complete
    transfer. BBA initialization leases its complete established SRAM layout,
    so staging allocation naturally fails while that driver owns the window.
    The format/count and 32-byte alignment rules are the same as
    \ref gdrom_direct_read_sectors_dma; the lease must cover the exact byte count.

    \retval 0 Every sector reached the leased SRAM range.
    \retval -1 Validation, ownership, transport, or hardware failure.
*/
int gdrom_direct_read_sectors_dma_gaps(
    gaps_sram_lease_t lease, size_t offset, uint32_t fad, size_t sectors,
    gdrom_direct_sector_type_t sector_type, uint32_t timeout,
    gdrom_direct_result_t *result);

/** \brief Queue a cooked or even-count raw read into leased GAPS SRAM.

    The caller must retain the lease until the returned request reaches a
    terminal state. Execution pins the lease before programming GD-DMA and
    unpins it before terminal publication. The normal request progress,
    cancellation, wait, callback, and destruction rules apply.

    \return A queued request, or `NULL` with errno set.
*/
cdrom_request_t *gdrom_direct_read_sectors_dma_gaps_async(
    gaps_sram_lease_t lease, size_t offset, uint32_t fad, size_t sectors,
    gdrom_direct_sector_type_t sector_type, uint32_t timeout,
    gdrom_direct_result_t *result,
    cdrom_request_callback_t callback, void *callback_data);

/** \brief Queue a direct SPI staged-read session.

    This format-selecting counterpart to \ref cdrom_stream_session_start issues one
    `CD_READ2` packet command and leaves its read-ahead range resident in the
    drive buffer. The application drains that range with ordinary
    \ref cdrom_stream_session_transfer_async requests. No BIOS GD-ROM command
    server syscall is used by either the session or its transfers.

    The session owns G1 continuously until its full range is transferred,
    cancellation, an error, or `idle_timeout`. Its status and every transfer
    status report `CDROM_REQUEST_BACKEND_DIRECT`. The range is limited by the
    SPI command's 16-bit sector-count field.

    \param fad            First absolute frame address; must be at least 150.
    \param sectors        Required count from 1 through 65535.
    \param sector_type    Exact 2048-byte sector format expected from the disc.
    \param start_timeout  Required nonzero startup timeout in milliseconds.
    \param idle_timeout   Required nonzero ready-idle timeout in milliseconds.

    \return               A queued direct session, or `NULL` with errno set.
*/
cdrom_stream_session_t *gdrom_direct_stream_session_start(
    uint32_t fad, size_t sectors,
    gdrom_direct_sector_type_t sector_type, uint32_t start_timeout,
    uint32_t idle_timeout);

/** \brief Exercise bounded direct-DMA abort and protection-fault recovery.

    This destructive controller diagnostic is intended for a dedicated test
    program, not application startup. `buffer` is always the only DMA
    destination and must satisfy the normal direct-DMA contract. The
    protection test changes only `SB_GDAPRO`: it deliberately excludes that
    valid buffer instead of programming an arbitrary physical address.

    The function performs, in order: a forced abort, a one-sector direct PIO
    reuse check, an excluded-protection-window DMA, and a final normal DMA.
    Every phase shares the supplied nonzero per-operation timeout. A return of
    `ENOTSUP` means the execution environment did not enforce/report the GD-DMA
    protection window; the final reuse attempt is still made when safe.

    \param  buffer       Destination aligned to 32 bytes in system RAM.
    \param  fad          First absolute frame address; must be at least 150.
    \param  sectors      Required count from 1 through 16.
    \param  sector_type  Mode-1/Mode-2 Form-1, or RAW2352 with an even count.
    \param  timeout      Required nonzero timeout for each diagnostic phase.
    \param  diagnostic   Complete result record; must not be `NULL`.
    \retval 0            All fault and post-fault checks behaved as expected.
    \retval -1           A check failed, with errno set and traces retained.
*/
int gdrom_direct_dma_diagnose(
    void *buffer, uint32_t fad, size_t sectors,
    gdrom_direct_sector_type_t sector_type, uint32_t timeout,
    gdrom_direct_dma_diagnostic_t *diagnostic);

/** @} */

__END_DECLS

#endif /* __DC_GDROM_DIRECT_H */
