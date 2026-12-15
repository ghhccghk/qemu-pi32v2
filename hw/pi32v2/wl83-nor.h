/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_NOR_H
#define WL83_NOR_H

const char *wl83_nor_flash_type(int64_t size);
uint32_t wl83_nor_load_xip(size_t *xip_size, Error **errp);

#endif
