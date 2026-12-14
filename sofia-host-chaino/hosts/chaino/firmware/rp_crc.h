/* Table-driven IEEE 802.3 CRC-32 (identical to Python zlib.crc32). */
#ifndef RP_CRC_H
#define RP_CRC_H

#include <stddef.h>
#include <stdint.h>

uint32_t rp_crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t rp_crc32(const void *data, size_t len);

#endif
