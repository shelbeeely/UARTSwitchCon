#ifndef MR_PIXEL_CORE_H
#define MR_PIXEL_CORE_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#define MR_MAX_PIXELS 240
typedef struct {
    uint8_t r,g,b;
} mr_rgb;
typedef struct {
    mr_rgb active[MR_MAX_PIXELS], staged[MR_MAX_PIXELS], output[MR_MAX_PIXELS];
    uint8_t received[(MR_MAX_PIXELS+7)/8];
    uint16_t count;
    uint8_t brightness, frame;
    bool staging;
} mr_pixels;
/* Hardware adapter must emit RGB values in the required wire order. */
typedef bool (*mr_show)(void *ctx, const mr_rgb *pixels, uint16_t count);
enum {
    MR_OK=0, MR_BAD_PACKET=1, MR_RANGE=2, MR_FRAME=3, MR_INCOMPLETE=4, MR_OUTPUT=5
};
bool mr_init(mr_pixels *p, uint16_t count);
/* A single 20-byte-or-smaller GATT message. No flash or OTA operations.
   reply gets [A7, opcode, sequence, result, optional data]. */
size_t mr_command(mr_pixels *p, const uint8_t *msg, size_t n,
                  uint8_t reply[8], mr_show show, void *ctx);
#endif
