/* KallistiOS ##version##
   Two sector-aligned linear textures, little-endian and without headers.
*/
#include <stdio.h>
#include "scene.h"

int main(void) {
    for(int night = 0; night < 2; ++night) {
        for(int y = 0; y < SCENE_HEIGHT; ++y) {
            for(int x = 0; x < SCENE_W; ++x) {
                uint16_t value = pixel(x, y, night);

                if(putchar(value & 255) == EOF || putchar(value >> 8) == EOF)
                    return EXIT_FAILURE;
            }
        }
    }

    return fflush(stdout) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
