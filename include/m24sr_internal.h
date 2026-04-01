#ifndef M24SR_INTERNAL_H
#define M24SR_INTERNAL_H

#include <stdint.h>

uint16_t m24sr_crc(const uint8_t *data, size_t len);

static int ensure_session(void);

#endif