/* SPDX-License-Identifier: GPL-3.0-only */
#include "flac.h"

/* Each row advances a byte's CRC by one more zero byte. Eight independent
 * lookups avoid carrying the CRC through every byte of a complete group. */
static const uint16_t table[8][256] = {
#include "crc16-table.h"
};

uint16_t flac_crc16(const uint8_t *at, uint32_t bytes)
{
    uint32_t crc = 0;
    while (bytes >= 8) {
        crc = table[7][(crc >> 8) ^ at[0]] ^ table[6][(crc ^ at[1]) & 255] ^
              table[5][at[2]] ^ table[4][at[3]] ^ table[3][at[4]] ^
              table[2][at[5]] ^ table[1][at[6]] ^ table[0][at[7]];
        at += 8;
        bytes -= 8;
    }
    while (bytes--)
        crc = ((crc << 8) & 0xffff) ^ table[0][(crc >> 8) ^ *at++];
    return (uint16_t)crc;
}
