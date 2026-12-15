/* KallistiOS ##version##
   The host writer and Dreamcast readback check share this RGB565 pattern.
*/
#ifndef SCENE_H
#define SCENE_H

#include <stdint.h>
#include <stdlib.h>

#define SCENE_W 256
#define SCENE_HEIGHT 128
#define SCENE_BYTES (SCENE_W * SCENE_HEIGHT * 2)

static inline int ridge(int x, int period) {
    return abs(x % (2 * period) - period);
}

static inline uint16_t pixel(int x, int y, int night) {
    static const uint16_t palette[2][13] = {
        { 0x5911, 0x81b3, 0xb274, 0xe334, 0xfc33, 0xfd51, 0xfe70,
          0xffb4, 0xb2b3, 0x61d0, 0x30ee, 0x1838, 0x1087 },
        { 0x0845, 0x108a, 0x18ee, 0x1991, 0x1273, 0x2356, 0x4498,
          0xe7ff, 0x2a75, 0x196f, 0x10ab, 0x1090, 0x0025 }
    };
    const uint16_t *p = palette[night];
    int dx = x - (night ? 92 : 164);
    int dy = y - (night ? 34 : 57);
    int radius = night ? 14 : 24;
    unsigned noise = (x * 173u + y * 911u) * (x + 37u * y + 53u);

    if(y < 82) {
        if(y >= 54 + ridge(x + 7, 39) + ridge(x, 8) / 2)
            return p[9];
        if(y >= 41 + ridge(x + 30, 48) + ridge(x, 11) / 2)
            return p[8];
        if(dx * dx + dy * dy <= radius * radius && (night || y < 57 || y % 4))
            return p[7];
        if(night && noise % 211 == 1)
            return p[7];
        return p[y / 12];
    }

    /* Broken reflections on the water, framed by a dark shoreline. */
    if(y > 149 - abs(x - 128) / 3 + ridge(x, 13) / 2)
        return p[12];
    if(abs(dx + ridge(y * 11, 16) - 8) < radius / 2 + (y - 82) / 3)
        return p[y % 3 ? 6 : 7];
    return p[(x + noise / 20000) % 31 < 4 ? 5 : 8 + (y - 82) / 15];
}
#endif
