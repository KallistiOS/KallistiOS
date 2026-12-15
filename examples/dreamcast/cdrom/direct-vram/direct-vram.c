/* KallistiOS ##version##

   Build with make. Put scenes.bin at the root of the same CD as the
   executable. Expect sunset followed by moonlight. Each 64 KiB texture
   goes straight from the drive into its final PVR allocation.
*/
#include <kos.h>
#include <dc/fs_iso9660.h>
#include <dc/gdrom_direct.h>
#include <stdio.h>
#include "scene.h"

#define GUARD 32
#define SECTORS (SCENE_BYTES / GDROM_DIRECT_SECTOR_SIZE)

_Static_assert(SCENE_BYTES % GDROM_DIRECT_SECTOR_SIZE == 0,
               "Each texture must occupy whole sectors");

/* Read back one word at a time. There is no second image in system RAM. */
static bool verify(pvr_ptr_t texture, int night) {
    volatile const uint16_t *words = texture;

    for(int i = 0; i < GUARD / 2; ++i) {
        if(words[i - GUARD / 2] != 0x5aa5 || words[i + SCENE_BYTES / 2] != 0xa55a) {
            puts("VRAM guard damaged");
            return false;
        }
    }

    for(int y = 0; y < SCENE_HEIGHT; ++y) {
        for(int x = 0; x < SCENE_W; ++x) {
            if(words[y * SCENE_W + x] != pixel(x, y, night)) {
                printf("Texture %d mismatch at %d,%d\n", night, x, y);
                return false;
            }
        }
    }

    printf("Texture %d verified %d bytes and both guards\n", night, SCENE_BYTES);
    return true;
}

static void display(pvr_ptr_t texture) {
    pvr_poly_cxt_t ctx;
    pvr_poly_hdr_t hdr;
    pvr_vertex_t quad[4] = {
        { .flags = PVR_CMD_VERTEX, .x = 64, .y = 112, .z = 1,
          .u = 0, .v = 0, .argb = 0xffffffff },
        { .flags = PVR_CMD_VERTEX, .x = 576, .y = 112, .z = 1,
          .u = 1, .v = 0, .argb = 0xffffffff },
        { .flags = PVR_CMD_VERTEX, .x = 64, .y = 368, .z = 1,
          .u = 0, .v = 1, .argb = 0xffffffff },
        { .flags = PVR_CMD_VERTEX_EOL, .x = 576, .y = 368, .z = 1,
          .u = 1, .v = 1, .argb = 0xffffffff }
    };

    pvr_poly_cxt_txr(&ctx, PVR_LIST_OP_POLY,
                     PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED,
                     SCENE_W, SCENE_HEIGHT, texture, PVR_FILTER_NONE);
    pvr_poly_compile(&hdr, &ctx);

    for(int frame = 0; frame < 180; ++frame) {
        if(pvr_wait_ready() < 0)
            arch_panic("PVR registration timeout");

        pvr_scene_begin();
        if(pvr_list_begin(PVR_LIST_OP_POLY) < 0
                || pvr_prim(&hdr, sizeof(hdr)) < 0
                || pvr_prim(quad, sizeof(quad)) < 0
                || pvr_list_finish() < 0 || pvr_scene_finish() < 0)
            arch_panic("PVR submission failed");
    }

    /* Let the last scene start rendering, then wait for its texture reads. */
    if(pvr_wait_ready() < 0 || pvr_wait_render_done() < 0)
        arch_panic("PVR still owns the texture");
}

static bool load_scenes(file_t fd, pvr_ptr_t day, pvr_ptr_t night) {
    iso9660_file_info_t info;
    gdrom_direct_sector_type_t format;
    gdrom_direct_result_t result;
    cdrom_request_t *request;
    cdrom_request_status_t status;
    int type;

    if(fs_iso9660_get_file_info(fd, &info) < 0 || info.size != 2 * SCENE_BYTES
            || info.ext_attr_length || info.file_unit_size || info.interleave_gap
            || (info.flags & ~ISO9660_FILE_HIDDEN) || info.extent_fad < 150
            || cdrom_get_status(NULL, &type) != 0) {
        puts("Expected two contiguous RGB565 textures in /cd/scenes.bin");
        return false;
    }

    /* Raw, blocking G1 DMA. Keep the texture aperture from pvr_mem_malloc. */
    format = type == CD_CDROM_XA || type == CD_CDI
        ? GDROM_DIRECT_SECTOR_MODE2_FORM1 : GDROM_DIRECT_SECTOR_MODE1;
    if(gdrom_direct_read_sectors_dma(day, info.extent_fad, SECTORS,
                                     format, 10000, &result) < 0) {
        perror("Direct VRAM read");
        return false;
    }
    if(result.transferred != SCENE_BYTES || !verify(day, 0))
        return false;

    /* The raw read did not move the file cursor. Queue the second picture
       through ISO9660, then render only the first while DMA owns the second. */
    if(fs_seek(fd, SCENE_BYTES, SEEK_SET) != SCENE_BYTES)
        return false;
    request = fs_iso9660_read_direct_async(fd, night, SECTORS, 10000, NULL, NULL);
    if(!request) {
        perror("ISO9660 VRAM read");
        return false;
    }

    display(day);
    bool timed_out = cdrom_request_wait(request, 15000, &status) < 0;
    if(timed_out) {
        (void)cdrom_request_cancel(request);
        if(cdrom_request_wait(request, 15000, NULL) < 0)
            arch_panic("GD DMA still owns the texture");
    }
    if(cdrom_request_wait_callback(request, 15000) < 0
            || cdrom_request_destroy(request) < 0)
        arch_panic("GD request did not retire");

    if(timed_out || status.state != CDROM_REQUEST_COMPLETE
            || status.backend != CDROM_REQUEST_BACKEND_DIRECT
            || status.completed_bytes != SCENE_BYTES
            || status.io_completed_bytes != SCENE_BYTES) {
        puts("Incomplete ISO9660 DMA read");
        return false;
    }
    if(!verify(night, 1))
        return false;

    display(night);
    return true;
}

int main(void) {
    file_t fd;
    pvr_ptr_t allocation[2] = { NULL, NULL };
    pvr_ptr_t texture[2];
    bool ok = false;

    if(fs_iso9660_get_backend() != FS_ISO9660_BACKEND_DIRECT) {
        puts("Direct ISO9660 backend required");
        return EXIT_FAILURE;
    }
    fd = fs_open("/cd/scenes.bin", O_RDONLY);
    if(fd == FILEHND_INVALID) {
        perror("/cd/scenes.bin");
        return EXIT_FAILURE;
    }
    if(pvr_init_defaults() < 0) {
        fs_close(fd);
        return EXIT_FAILURE;
    }

    for(int i = 0; i < 2; ++i) {
        allocation[i] = pvr_mem_malloc(SCENE_BYTES + 2 * GUARD);
        if(!allocation[i])
            goto out;

        texture[i] = (uint8_t *)allocation[i] + GUARD;
        volatile uint16_t *words = texture[i];
        for(int j = 0; j < GUARD / 2; ++j) {
            words[j - GUARD / 2] = 0x5aa5;
            words[j + SCENE_BYTES / 2] = 0xa55a;
        }
    }

    ok = load_scenes(fd, texture[0], texture[1]);
out:
    fs_close(fd);
    for(int i = 0; i < 2; ++i) {
        if(allocation[i])
            pvr_mem_free(allocation[i]);
    }
    if(pvr_shutdown() < 0)
        ok = false;

    puts(ok ? "DIRECT-VRAM PASS" : "DIRECT-VRAM FAIL");
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
