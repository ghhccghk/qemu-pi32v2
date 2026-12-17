/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_NOR_H
#define WL83_NOR_H

typedef struct WL83NorMapping {
    size_t xip_size;
    uint32_t raw_address;
    uint32_t raw_offset;
    uint32_t raw_size;
} WL83NorMapping;

const char *wl83_nor_flash_type(int64_t size);
uint32_t wl83_nor_prepare(WL83NorMapping *mapping, bool boot,
                          uint32_t sdram_base, uint64_t sdram_size,
                          GBytes **xip, GBytes **sdram, Error **errp);

#endif
