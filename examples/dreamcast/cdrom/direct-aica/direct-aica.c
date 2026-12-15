/* Compare 17 sectors loaded into unplayed AICA RAM with a main RAM read. */
#include <kos.h>
#include <dc/cdrom.h>
#include <dc/gdrom_direct.h>
#include <dc/sound/sound.h>
#include <dc/spu.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

KOS_INIT_FLAGS(INIT_DEFAULT);

#define TEST_SECTORS (GDROM_DIRECT_DMA_MAX_SECTORS + 1u)
#define TEST_BYTES (TEST_SECTORS * GDROM_DIRECT_SECTOR_SIZE)

_Alignas(32) static uint8_t expected[TEST_BYTES];
_Alignas(32) static uint8_t sound[TEST_BYTES];

int main(void) {
    gdrom_direct_probe_result_t probe;
    gdrom_direct_result_t result = {0};
    gdrom_direct_sector_type_t format;
    cd_toc_t toc;
    uint32_t offset;
    uint32_t fad;

    if(hardware_sys_mode(NULL) != HW_TYPE_RETAIL) {
        puts("GD-AICA SKIP: retail Dreamcast required");
        return EXIT_FAILURE;
    }
    if(gdrom_direct_probe(&probe, 4000) < 0
            || gdrom_direct_read_toc(&toc, false, 4000, NULL) < 0) {
        printf("GD-AICA FAIL: disc probe/TOC errno=%d\n", errno);
        return EXIT_FAILURE;
    }
    fad = cdrom_locate_data_track(&toc);
    if(!fad) {
        puts("GD-AICA FAIL: no low-density data track");
        return EXIT_FAILURE;
    }
    format = probe.status.disc_type == CD_CDROM_XA
             || probe.status.disc_type == CD_CDI
        ? GDROM_DIRECT_SECTOR_MODE2_FORM1 : GDROM_DIRECT_SECTOR_MODE1;

    if(gdrom_direct_read_sectors_dma(expected, fad, TEST_SECTORS,
                                     format, 4000, NULL) < 0) {
        printf("GD-AICA FAIL: reference disc read errno=%d\n", errno);
        return EXIT_FAILURE;
    }
    if(snd_init() < 0) {
        puts("GD-AICA FAIL: sound init");
        return EXIT_FAILURE;
    }
    /* Only a completed load transfers ownership of the allocation to us. */
    if(gdrom_direct_load_aica(&offset, fad, TEST_SECTORS, format, 500, &result) < 0) {
        printf("AICA load failed (errno=%d)\n", errno);
        snd_shutdown();
        return EXIT_FAILURE;
    }

    spu_memread(sound, offset, sizeof(sound));
    snd_mem_free(offset);
    snd_shutdown();

    if(result.transferred != TEST_BYTES || memcmp(sound, expected, TEST_BYTES)) {
        puts("AICA data mismatch");
        return EXIT_FAILURE;
    }

    printf("Verified %lu bytes in wave RAM\n", (unsigned long)result.transferred);
    return EXIT_SUCCESS;
}
