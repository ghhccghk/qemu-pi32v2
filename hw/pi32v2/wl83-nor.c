/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/crc-ccitt.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/loader.h"
#include "system/block-backend.h"
#include "system/block-backend-io.h"
#include "system/blockdev.h"
#include "wl83-nor.h"

#define WL83_XIP_BASE 0x08000000
#define WL83_MIN_XIP_SIZE 0x40000
#define WL83_RECORD_SIZE 32
#define WL83_DIRECTORY_KEY 0xffff

const char *wl83_nor_flash_type(int64_t size)
{
    switch (size) {
    case MiB:
        return "w25q80bl";
    case 2 * MiB:
        return "s25fl016k";
    case 8 * MiB:
        return "w25q64";
    default:
        return NULL;
    }
}

/* SDK SDFILE records and the packaged demo's block encoding. */
static void wl83_nor_decode(uint8_t *bytes, uint16_t seed)
{
    for (size_t i = 0; i < WL83_RECORD_SIZE; i++) {
        bytes[i] ^= seed;
        seed = (seed << 1) ^ ((seed & 0x8000) ? 0x1021 : 0);
    }
}

static bool wl83_nor_check_record(const uint8_t *bytes, Error **errp)
{
    uint16_t crc = crc_ccitt_false(0, bytes + 2, WL83_RECORD_SIZE - 2);

    if (lduw_le_p(bytes) != crc) {
        error_setg(errp, "wl83-nor: SDFILE record CRC mismatch");
        return false;
    }
    return true;
}

uint32_t wl83_nor_load_xip(WL83NorMapping *mapping, Error **errp)
{
    DriveInfo *drive = drive_get(IF_MTD, 0, 0);
    BlockBackend *blk;
    g_autofree uint8_t *raw = NULL;
    uint8_t record[WL83_RECORD_SIZE];
    uint8_t *mapped;
    uint32_t flash_base = 0, entry, area_size, app_offset, app_size;
    size_t nor_size, mapped_size;
    bool found = false;
    int64_t length;
    int ret;

    if (!drive) {
        error_setg(errp, "wl83-nor: boot-nor requires an MTD drive");
        return 0;
    }
    blk = blk_by_legacy_dinfo(drive);
    length = blk_getlength(blk);
    if (length < 0) {
        error_setg_errno(errp, -length, "wl83-nor: cannot get MTD image size");
        return 0;
    }
    if (!wl83_nor_flash_type(length)) {
        error_setg(errp,
                   "wl83-nor: boot-nor requires a 1, 2 or 8 MiB SDK NOR image");
        return 0;
    }
    nor_size = length;
    raw = g_malloc(nor_size);
    ret = blk_pread(blk, 0, nor_size, raw, 0);
    if (ret < 0) {
        error_setg_errno(errp, -ret, "wl83-nor: cannot read MTD image");
        return 0;
    }
    memcpy(record, raw, sizeof(record));
    wl83_nor_decode(record, WL83_DIRECTORY_KEY);
    if (!wl83_nor_check_record(record, errp)) {
        return 0;
    }
    for (size_t offset = WL83_RECORD_SIZE;
         offset <= nor_size - WL83_RECORD_SIZE;
         offset += WL83_RECORD_SIZE) {
        memcpy(record, raw + offset, sizeof(record));
        wl83_nor_decode(record, WL83_DIRECTORY_KEY);
        if (!wl83_nor_check_record(record, errp)) {
            return 0;
        }
        if (!memcmp(record + 16, "app_dir_head", sizeof("app_dir_head"))) {
            flash_base = ldl_le_p(record + 4);
            found = true;
            break;
        }
        if (lduw_le_p(record + 14)) {
            break;
        }
    }
    if (!found) {
        error_setg(errp, "wl83-nor: SDFILE has no app_dir_head");
        return 0;
    }
    if ((flash_base & (WL83_RECORD_SIZE - 1)) ||
        flash_base > nor_size - WL83_MIN_XIP_SIZE) {
        error_setg(errp,
                   "wl83-nor: application window is outside NOR or unaligned");
        return 0;
    }
    mapped = raw + flash_base;
    wl83_nor_decode(mapped, WL83_DIRECTORY_KEY);
    wl83_nor_decode(mapped + WL83_RECORD_SIZE,
                    WL83_DIRECTORY_KEY ^ (WL83_RECORD_SIZE >> 2));
    if (!wl83_nor_check_record(mapped, errp) ||
        !wl83_nor_check_record(mapped + WL83_RECORD_SIZE, errp)) {
        return 0;
    }
    if (memcmp(mapped + 16, "app_area_head", sizeof("app_area_head")) ||
        memcmp(mapped + WL83_RECORD_SIZE + 16, "app.bin", sizeof("app.bin"))) {
        error_setg(errp, "wl83-nor: unsupported SDK application directory");
        return 0;
    }
    entry = ldl_le_p(mapped + 4);
    area_size = ldl_le_p(mapped + 8);
    if (area_size < 2 * WL83_RECORD_SIZE ||
        area_size > nor_size - flash_base) {
        error_setg(errp, "wl83-nor: invalid application area length");
        return 0;
    }
    app_offset = ldl_le_p(mapped + WL83_RECORD_SIZE + 4);
    app_size = ldl_le_p(mapped + WL83_RECORD_SIZE + 8);
    if (app_offset < 2 * WL83_RECORD_SIZE ||
        app_offset > area_size || app_size > area_size - app_offset ||
        app_size < 2 || (entry & 1) ||
        entry != WL83_XIP_BASE + app_offset) {
        error_setg(errp,
                   "wl83-nor: invalid application entry or payload range");
        return 0;
    }
    /* Preserve the original demo_hello mapping as the minimum. */
    mapped_size = MAX(WL83_MIN_XIP_SIZE, ROUND_UP(area_size, WL83_RECORD_SIZE));
    for (size_t offset = 2 * WL83_RECORD_SIZE;
         offset <= app_offset - WL83_RECORD_SIZE; offset += WL83_RECORD_SIZE) {
        uint32_t vm_start, vm_size;

        memcpy(record, mapped + offset, sizeof(record));
        wl83_nor_decode(record, WL83_DIRECTORY_KEY ^ (offset >> 2));
        if (memcmp(record + 16, "VM", sizeof("VM"))) {
            continue;
        }
        if (!wl83_nor_check_record(record, errp)) {
            return 0;
        }
        vm_start = ldl_le_p(record + 4);
        vm_size = ldl_le_p(record + 8);
        if (vm_start < flash_base + area_size || vm_start >= nor_size ||
            (vm_start & (WL83_RECORD_SIZE - 1)) ||
            !vm_size || vm_size > nor_size - vm_start) {
            error_setg(errp, "wl83-nor: invalid VM partition range");
            return 0;
        }
        /* Include SDK resources, ending before the live VM window. */
        mapped_size = vm_start - flash_base;
        mapping->vm_address = WL83_XIP_BASE + vm_start - flash_base;
        mapping->vm_offset = vm_start;
        mapping->vm_size = vm_size;
        break;
    }
    for (size_t offset = 2 * WL83_RECORD_SIZE; offset < mapped_size;
         offset += WL83_RECORD_SIZE) {
        wl83_nor_decode(mapped + offset, WL83_DIRECTORY_KEY ^ (offset >> 2));
    }
    if (lduw_le_p(mapped + WL83_RECORD_SIZE + 2) !=
        crc_ccitt_false(0, mapped + app_offset, app_size)) {
        error_setg(errp, "wl83-nor: application payload CRC mismatch");
        return 0;
    }
    rom_add_blob_fixed("wl83-nor.xip", mapped, mapped_size, WL83_XIP_BASE);
    mapping->xip_size = mapped_size;
    return entry;
}
