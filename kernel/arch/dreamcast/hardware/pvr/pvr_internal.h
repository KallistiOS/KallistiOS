/* KallistiOS ##version##

   pvr_internal.h
   Copyright (C) 2002, 2003, 2004 Megan Potter

 */

#ifndef __PVR_INTERNAL_H
#define __PVR_INTERNAL_H

/* Various implementation details are contained in here; this should only ever
   be included by modules in this directory.

   Everything from here down is considered internal to the implementation
   and may change without notice. So please don't rely on it in your
   code. If something is needed from this, an external interface should
   be added to dc/pvr.h. */

#include <stdbool.h>
#include <kos/sem.h>
#include <dc/vblank.h>

/**** State stuff ***************************************************/

/* The internal workings of the PVR2 are quite complex, and thank goodness
   we have the TA to help us with this setup process for each frame, or
   it'd be a LOT more work!

   Basically you have three different sets of buffers while registering
   scene data:

   1) Vertex buffer: this is a PVR RAM buffer that holds processed vertex
      data as it is fed to the TA
   2) Object pointer buffer: this is essentially an array of lists which
      holds data about which objects appear may appear in which tiles; for
      some odd reason, it grows down (probably so you don't have to pre-size
      vertex and OPB buffers, kinda like heap and stack)
   3) Tile matrix: this has a fixed-size entry for each tile on that will
      be rendered to; each active list must have a pointer into the OPB,
      or an "end of list" marker to mark it as have no OPB space

   As the TA collects data, the buffers may start to overflow if you have
   a lot of polygons, and that's what the grow space is about. It is
   initially using a fairly small amount of PVR RAM to hold the data
   structures, but as it overflows the bins for each tile, it must
   allocate a new block.

   3D processing proceeds in a pipeline fashion. There are four functional
   units we have to consider in this process: the main CPU, the tile
   accelerator, the ISP/TSP, and the visual output.

   If vertex DMA is enabled, then the TA may optionally be fed by the CPU,
   which will free it up from stalls that may happen with certain polygons
   when feeding the TA, as well as enabling other benefits.

   So in an ideal situation with no DMA enabled, it looks like this:

   VBlanks  SH4-to-TA   ISP/TSP         View
   0        ->T0        -           -
   1        ->T1        T0->F0          -
   2        ->T0        T1->F1          F0
   3        ->T1        T0->F0          F1
   ...

   When vertex DMA is enabled, we go into a naive 3-stage setup. This can
   be improved later, but it's a start for now.

   In this mode, we augment the timing diagram above:

   VBlanks  SH4-to-RAM  DMA-to-TA   ISP/TSP         View
   0        ->R0        -       -           -
   1        ->R1        R0->T0      -           -
   2        ->R0        R1->T1      T0->F0          -
   3        ->R1        R0->T0      T1->F1          F0
   4        ->R0        R1->T1      T0->F0          F1
   ...

   In the current naive implementation, everything is timed off of vblank
   interrupts. So the program can write vertices to the RAM buffers as long
   as it wants. On the first vblank where the current RAM buffers are filled
   up, DMA proceeds from the filled buffer to the TA. On the first vblank
   where all the TA transfers have completed, ISP/TSP rendering is started.
   On the first vblank where a frame has been completed, the view is switched
   to the frame. Thus everything sort of cascades in natural order when it's
   ready. This also solves the issue in previous versions where one would
   write a single frame and it'd never show up unless you push through
   several more frames. For example, a single frame written would look
   like this:

   VBlanks  SH4-to-RAM  DMA-to-TA   ISP/TSP         View
   0        ->R0        -       -           -
   1        -       R0->T0      -           -
   2        -       -       T0->F0          -
   3        -       -       -           F0

   Another example, if the CPU spent more than 16msec generating data in the
   SH4-to-RAM phase, it might look like this at 30fps:

   VBlanks  SH4-to-RAM  DMA-to-TA   ISP/TSP         View
   0        ->R0        -       -           -
   1        -       R0->T0      -           -
   2        ->R1        -       T0->F0          -
   3        -       R1->T1      -           F0
   4        ->R0        -       T1->F1          F0
   5        -       R0->T0      -           F1
   6        ->R1        -       T0->F0          F1
   ...

   Note that in the case where the potentially bigger frames cause the DMA-to-TA
   or ISP/TSP phases to take longer than one frame, they are allowed to expand
   into the next slot gracefully.

 */

/* Total number of OPBs. Matches the count of pvr_list_t elements */
#define PVR_OPB_COUNT   5

// TA buffers structure: we have two sets of these
typedef struct {
    uint32_t  vertex, vertex_size;            /* Vertex buffer */
    uint32_t  opb, opb_size;                  /* Object pointer buffers, size */
    uint32_t  opb_addresses[PVR_OPB_COUNT];        /* Object pointer buffers (of each type) */
    uint32_t  tile_matrix, tile_matrix_size;  /* Tile matrix, size */
    uint32_t  opb_overflow_count;             /* Extra OPB space after opb_size for TA overflow */
    uint32_t  opb_overflow_size;              /* Size of that space: opb_overflow_count OPB sets of the largest list group */
    uint32_t  tile_matrix_key;                /* Settings (group presort mask) the tile matrix was written with */
} pvr_ta_buffers_t;

// DMA buffers structure: we have two sets of these
typedef struct {
    uint8_t     *base[PVR_OPB_COUNT];  // DMA buffers, if assigned
    uint32_t    ptr[PVR_OPB_COUNT];    // DMA buffer write pointer, if used
    uint32_t    size[PVR_OPB_COUNT];   // DMA buffer sizes, or zero if none
    uint32_t    sent[PVR_OPB_COUNT];   // Start of the part not yet given to the DMA (the current list group's)
    int         ready;                 // >0 if these buffers are ready to be DMAed
} pvr_dma_buffers_t;

// Frame buffers structure: we have two sets of these
typedef struct {
    uint32_t  frame, frame_size;      // Output frame buffer, size
} pvr_frame_buffers_t;

/* PVR status structure; not only will this hold status information,
   but it will also server as the wait object for the frame-complete
   genwaits. */
typedef struct {
    // If this is zero, then this state isn't valid
    int     valid;

    // General configuration
    uint32_t  lists_enabled;            // opb_completed's value when we're ready to render
    uint32_t  list_reg_mask;            // Active lists register mask
    int       dma_mode;                 // 1 if we are using DMA to transfer vertices
    int       opb_size[PVR_OPB_COUNT];  // opb size flags

    // Pipeline state
    int     ram_target;                 // RAM buffer we're writing into
                                        // (^1 == RAM buffer we're DMAing from)
    int     ta_target;                  // TA buffer we're writing (or DMAing) into
                                        // (^1 == TA buffer we're rendering from)
    int     view_target;                // Frame buffer we're viewing
                                        // (^1 == frame buffer we're rendering to)

    pvr_list_t  list_reg_open;          // Which list is open for registration, if any? (non-DMA only)
    uint32_t  lists_closed;             // (1 << idx) for each list which the SH4 has lost interest in
    uint32_t  lists_transferred;        // (1 << idx) for each list which has completely transferred to the TA
    uint32_t  lists_to_dma;             // (1 << idx) for each list the running vertex DMA has yet to send (DMA mode only)
    int       dma_target;               // RAM buffer the running vertex DMA sends from
    uint32_t  dma_start[PVR_OPB_COUNT]; // Part of each list's RAM buffer the running vertex DMA sends
    uint32_t  dma_end[PVR_OPB_COUNT];
    uint8_t   lists_done[PVR_OPB_COUNT];// Done interrupts received for each list in this scene (one per group)

    // List continuation state
    int       group_count;               // List groups per scene (>= 1)
    int       group_cur;                 // Group being submitted
    int       group_next;                // Group the TA moves on to after the one being sent, or 0 after a scene's last
    int       group_fed;                 // >0 once the TA has been given every list of the group being sent
    int       group_sync;                // >0 if a group was sent and not waited for (pvr_group_sync())
    uint32_t  group_presort;             // (1 << group) for each group whose TR list is presorted
    uint32_t  group_lists[PVR_MAX_LIST_GROUPS];      // (1 << idx) for each list the group has bins for
    uint32_t  group_reg_mask[PVR_MAX_LIST_GROUPS];   // TA_ALLOC_CTRL value of each group
    uint32_t  group_opb[PVR_MAX_LIST_GROUPS];        // Offset of each group's first OPBs from the OPB area
    uint32_t  group_bin_size[PVR_MAX_LIST_GROUPS][PVR_OPB_COUNT]; // Bin size of each list in each group, in bytes
    uint8_t   lists_done_target[PVR_OPB_COUNT];      // Done interrupts expected per scene for each list (groups using it)

    semaphore_t         dma_lock;       // Locked if a DMA is in progress (vertex or texture), or a list group being sent
    int     ta_checked_ready;           // >0 if the TA has been checked to be ready for the new scene
    int     ta_busy;                    // >0 if a scene is ongoing and the TA hasn't signaled completion
    int     render_busy;                // >0 if a render is in progress
    int     render_completed;           // >1 if a render has recently finished

    // Memory pointers / buffers
    pvr_dma_buffers_t   dma_buffers[2];     // DMA buffers (if any)
    pvr_ta_buffers_t    ta_buffers[2];      // TA buffers
    pvr_frame_buffers_t frame_buffers[2];   // Frame buffers
    uint32_t            texture_base;       // Start of texture RAM

    // Screen size / clipping constants
    int       w, h;                       // Screen width, height
    int       tw, th;                     // Screen tile width, height
    uint32_t  tsize_const;                // Screen tile size constant
    float     zclip;                      // Z clip plane
    uint32_t  pclip_left, pclip_right;    // X pixel clip constants
    uint32_t  pclip_top, pclip_bottom;    // Y pixel clip constants
    uint32_t  pclip_x, pclip_y;           // Composited clip constants
    uint32_t  bg_color;                   // Background color in ARGB format

    /* Running statistics on the PVR system. All vars are in terms
       of nanoseconds. */
    uint64_t frame_last_time;            // When did the last frame completion occur?
    uint64_t buf_start_time;             // When did the last DMA buffer fill begin?
    uint64_t reg_start_time;             // When did the last registration begin?
    uint64_t rnd_start_time;             // When did the last render begin?
    uint64_t frame_last_len;             // VBlank-to-VBlank length for the last frame (1.0/FrameRate)
    uint64_t buf_last_len;               // Cumulative buffer fill time for the last frame
    uint64_t reg_last_len;               // Registration time for the last frame
    uint64_t rnd_last_len;               // Render time for the last frame
    size_t   vbl_count;                  // VBlank counter for animations and such
    size_t   frame_count;                // Total number of viewed frames
    size_t   vtx_buf_used;               // Vertex buffer used size for the last frame
    size_t   vtx_buf_used_max;           // Maximum used vertex buffer size
    size_t   opb_ovf_used;               // OPB overflow space used for the last frame
    size_t   opb_ovf_used_max;           // Maximum used OPB overflow space

    // Handle for the vblank interrupt
    vblhnd_t    *vbl_handle;

    // Non-zero if FSAA was enabled at init time.
    int     fsaa;

    // Non-zero if using double-buffering for the vertex buffer.
    int     vbuf_doublebuf;

    // True if the next frame is rendered to a texture
    bool    next_to_texture;

    // True if the frame processed by the TA is rendered to a texture
    bool    curr_to_texture;

    // True if the frame processed by the CORE is rendered to a texture
    bool    was_to_texture;

    // Render pitch for to-texture mode for the current frame
    int     to_txr_rp;

    // Render pitch for to-texture mode for the next frame
    int     next_to_txr_rp;

    // Render target dimensions for to-texture mode for the current frame
    uint32_t  to_txr_w;
    uint32_t  to_txr_h;
    uint32_t  to_txr_stride_px;

    // Render target dimensions for to-texture mode for the next frame
    uint32_t  next_to_txr_w;
    uint32_t  next_to_txr_h;
    uint32_t  next_to_txr_stride_px;

    // Output address for to-texture mode for the current frame
    uint32_t  to_txr_addr;

    // Output address for to-texture mode for the next frame
    uint32_t  next_to_txr_addr;
} pvr_state_t;

/* There will be exactly one of these in KOS (in pvr_globals.c) */
extern volatile pvr_state_t pvr_state;

/* Background plane structure */
typedef struct pvr_bkg_poly {
    uint32_t    flags1, flags2;
    uint32_t    dummy;
    float       x1, y1, z1;
    uint32_t    argb1;
    float       x2, y2, z2;
    uint32_t    argb2;
    float       x3, y3, z3;
    uint32_t    argb3;
} pvr_bkg_poly_t;

/**** pvr_buffers.c ***************************************************/

/* Initialize buffers for TA/ISP/TSP usage */
void pvr_allocate_buffers(const pvr_init_params_t *params);

/* Done interrupts list `list` raises up to the end of group `group`: one
   per group from 0 to `group` that has the list. */
static inline int pvr_lists_done_by(int group, int list) {
    int g, n = 0;

    for(g = 0; g <= group; g++)
        n += !!(pvr_state.group_lists[g] & BIT(list));

    return n;
}

/* Fill the tile matrices (after it's initialized) */
void pvr_init_tile_matrices(void);

/* Rewrite a TA buffer's tile matrix if it doesn't match the current settings
   (sort mode of each group). */
void pvr_sync_tile_matrix(int which);

/* The region array (RA), called the tile matrix in KOS: a zero header of
   PVR_TILE_MATRIX_HEADER_SIZE bytes, a dummy entry, then the entries of the
   tiles. Each entry is six words: a control word and the addresses of the
   tile's first object pointer block for the OP, OP modifier, TR, TR
   modifier and PT lists, in that order. A list address with bit 31 set
   (PVR_RA_LIST_EMPTY) means an empty list.

   pvr_ra_write() writes the tiles in column order (x outer, y inner), with
   one entry per group for each tile, consecutive and in group order. */

#define PVR_TILE_MATRIX_HEADER_SIZE 0x48

#define PVR_RA_ENTRY_WORDS  6           /* Words per region array entry */

#define PVR_RA_LAST         BIT(31)     /* Last entry of the array */
#define PVR_RA_ZKEEP        BIT(30)     /* Keep depth (and colour) from the previous entry */
#define PVR_RA_PRESORT      BIT(29)     /* Presort the TR list of this entry */
#define PVR_RA_NO_WRITEOUT  BIT(28)     /* Don't write the tile out after this entry.
                                           On a tile's last entry the tile is
                                           never written; on the array's last
                                           entry the render never finishes. */
#define PVR_RA_TILE_Y(y)    ((uint32_t)(y) << 8)
#define PVR_RA_TILE_X(x)    ((uint32_t)(x) << 2)
#define PVR_RA_FLAGS_MASK   (PVR_RA_ZKEEP | PVR_RA_PRESORT | PVR_RA_NO_WRITEOUT)

#define PVR_RA_LIST_EMPTY   0x80000000

/* One group of the region array, i.e. one entry per tile. */
typedef struct pvr_ra_group {
    /* Control word flags for this group's entries: any of PVR_RA_ZKEEP,
       PVR_RA_PRESORT and PVR_RA_NO_WRITEOUT. The writer adds the tile
       position, and PVR_RA_LAST on the final entry of the array. */
    uint32_t    flags;

    /* VRAM address (32-bit area offset) of the first object pointer block of
       tile 0 for each list, or PVR_RA_LIST_EMPTY. Tile n's block is at
       opb[list] + bin_size[list] * n, n = tw * y + x. */
    uint32_t    opb[PVR_OPB_COUNT];

    /* First-block size of each list in this group, in bytes */
    uint32_t    bin_size[PVR_OPB_COUNT];
} pvr_ra_group_t;

/* Write a full region array at VRAM offset tile_matrix (the address that
   goes into PVR_ISP_TILEMAT_ADDR; the header goes before it): the dummy
   entry, then group_count entries per tile of a tw x th grid, entry p taking
   its flags, list bases and bin sizes from groups[p]. Returns the size in
   bytes from tile_matrix to the end of the array. */
size_t pvr_ra_write(uint32_t tile_matrix, int tw, int th,
                    const pvr_ra_group_t *groups, int group_count);

/* Size in bytes from tile_matrix to the end of such an array. */
#define PVR_RA_SIZE(tw, th, group_count) \
    (4 * PVR_RA_ENTRY_WORDS * (1 + (tw) * (th) * (group_count)))

/* Rewrite the control word of every entry of group p of an array written by
   pvr_ra_write() (same tw, th and group_count), with the given flags. Writes
   whole control words without reading VRAM; sets PVR_RA_LAST again on the
   final entry. */
void pvr_ra_set_flags(uint32_t tile_matrix, int tw, int th, int group_count,
                      int p, uint32_t flags);

/* Control word flags of group p of group_count, presorted or not:
   PVR_RA_ZKEEP on all groups but the first, PVR_RA_NO_WRITEOUT on all but
   the last. */
uint32_t pvr_ra_group_flags(int p, int group_count, bool presort);


/**** pvr_misc.c ******************************************************/

/* Move the TA on to list group `group` of the scene being registered: its
   first OPBs and bin sizes, then TA_LIST_CONT. The previous group's lists
   must all be done. */
void pvr_ta_continue_group(int group);

/* What event is happening (for pvr_sync_stats)? */
#define PVR_SYNC_VBLANK     1   /* VBlank IRQ */
#define PVR_SYNC_BUFSTART   2   /* DMA buffer fill started */
#define PVR_SYNC_BUFDONE    3   /* DMA buffer fill complete */
#define PVR_SYNC_REGSTART   4   /* Registration started */
#define PVR_SYNC_REGDONE    5   /* Registration complete */
#define PVR_SYNC_RNDSTART   6   /* Render started */
#define PVR_SYNC_RNDDONE    7   /* Render complete IRQ */
#define PVR_SYNC_PAGEFLIP   8   /* View page was flipped */

/* Update statistical counters */
void pvr_sync_stats(int event);

/* Synchronize the viewed page with what's in pvr_state */
void pvr_sync_view(void);

/* Synchronize the registration buffer with what's in pvr_state */
void pvr_sync_reg_buffer(void);

/* Begin a render operation that has been queued completely */
void pvr_begin_queued_render(void);

/* Generate synthetic polygon headers for the given list type (to submit
   blank lists that the user forgot) */
void pvr_blank_polyhdr(int type);

/* Same as above, but generates into a buffer instead of submitting. */
void pvr_blank_polyhdr_buf(int type, pvr_poly_hdr_t * buf);


/**** pvr_irq.c *******************************************************/

/* Interrupt handlers for PVR events */
void pvr_int_handler(uint32_t code, void *data);
void pvr_vblank_handler(uint32_t code, void *data);

/* Give the TA the current list group's lists that were collected in the
   scene's RAM buffers (`lists`, sent by DMA in list order; none without
   vertex DMA) and, if `next` isn't 0, move it on to list group `next` once
   it has taken every list of the group. Returns once the first DMA has
   started: the rest goes on from interrupts, and pvr_group_sync() waits for
   it. A group or DMA started before is waited for first. */
void pvr_group_send(uint32_t lists, int next);

/* Wait until the group given to pvr_group_send() has reached the TA and the
   TA has moved on, as a list submitted directly needs. */
void pvr_group_sync(void);

#endif
