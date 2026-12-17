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
#define WL83_LZ4_HEADER_SIZE 16
#define WL83_LZ4_STAGING_ADDRESS 0x0010b000

const char *wl83_nor_flash_type(int64_t size)
{
    switch (size) {
    case MiB:
        return "w25q80bl";
    case 2 * MiB:
        return "s25fl016k";
    case 4 * MiB:
        return "w25q32";
    case 8 * MiB:
        return "w25q64";
    case 16 * MiB:
        return "is25lp128";
    case 32 * MiB:
        return "w25q256";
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

/* Accumulate an LZ4 length, bounded by the remaining output capacity. */
static bool wl83_lz4_length(const uint8_t **src, const uint8_t *end,
                            size_t available, size_t *length)
{
    unsigned extension;

    if (*length > available) {
        return false;
    }
    if (*length < 15) {
        return true;
    }
    do {
        if (*src == end) {
            return false;
        }
        extension = *(*src)++;
        if (extension > available - *length) {
            return false;
        }
        *length += extension;
    } while (extension == 255);
    return true;
}

static bool wl83_lz4_decode(const uint8_t *src, size_t src_size,
                            uint8_t *dst, size_t dst_size)
{
    const uint8_t *end = src + src_size;
    size_t written = 0;

    while (src < end) {
        uint8_t token = *src++;
        size_t literals = token >> 4;
        size_t match = token & 15;
        uint16_t offset;

        if (!wl83_lz4_length(&src, end, dst_size - written, &literals) ||
            literals > end - src) {
            return false;
        }
        memcpy(dst + written, src, literals);
        src += literals;
        written += literals;
        if (src == end) {
            return written == dst_size;
        }
        if (end - src < 2 || dst_size - written < 4) {
            return false;
        }
        offset = lduw_le_p(src);
        src += 2;
        if (!offset || offset > written ||
            !wl83_lz4_length(&src, end, dst_size - written - 4, &match)) {
            return false;
        }
        match += 4;
        /* The match may refer to bytes produced by this same copy. */
        for (size_t i = 0; i < match; i++) {
            dst[written + i] = dst[written + i - offset];
        }
        written += match;
    }
    return false;
}

static GBytes *wl83_nor_unpack_sdram(const uint8_t *app, size_t app_size,
                                      uint32_t entry, uint32_t sdram_base,
                                      uint64_t sdram_size, Error **errp)
{
    g_autofree uint8_t *plain = NULL;
    uint32_t size, offset;

    /* Legacy SDK uboot_lz4.exe emits this header when no dictionary is used. */
    if (app_size <= WL83_LZ4_HEADER_SIZE || ldl_le_p(app) ||
        ldl_le_p(app + 4) || ldl_le_p(app + 8) != WL83_LZ4_STAGING_ADDRESS) {
        error_setg(errp, "wl83-nor: unsupported SDRAM LZ4 application header");
        return NULL;
    }
    size = ldl_le_p(app + 12);
    offset = entry - sdram_base;
    if (entry < sdram_base || offset >= sdram_size || size < 2 ||
        size > sdram_size - offset) {
        error_setg(errp, "wl83-nor: SDRAM application is outside configured RAM");
        return NULL;
    }
    plain = g_malloc(size);
    if (!wl83_lz4_decode(app + WL83_LZ4_HEADER_SIZE,
                         app_size - WL83_LZ4_HEADER_SIZE, plain, size)) {
        error_setg(errp, "wl83-nor: invalid SDRAM LZ4 application data");
        return NULL;
    }
    return g_bytes_new_take(g_steal_pointer(&plain), size);
}

uint32_t wl83_nor_prepare(WL83NorMapping *mapping, bool boot,
                          uint32_t sdram_base, uint64_t sdram_size,
                          GBytes **xip, GBytes **sdram, Error **errp)
{
    DriveInfo *drive = drive_get(IF_MTD, 0, 0);
    BlockBackend *blk;
    g_autofree uint8_t *raw = NULL;
    g_autoptr(GBytes) unpacked = NULL;
    uint8_t record[WL83_RECORD_SIZE];
    uint8_t *mapped;
    uint32_t flash_base = 0, entry, area_size, app_offset, app_size;
    size_t nor_size, mapped_size;
    bool found = false, compressed;
    int64_t length;
    int ret;

    if (!drive) {
        error_setg(errp, "wl83-nor: %s requires an MTD drive",
                   boot ? "boot-nor" : "nor-tail");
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
                   "wl83-nor: %s requires a 1, 2, 4, 8, 16 or 32 MiB SDK NOR image",
                   boot ? "boot-nor" : "nor-tail");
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
    compressed = !memcmp(mapped + WL83_RECORD_SIZE + 16,
                         "app.lz4", sizeof("app.lz4"));
    if (memcmp(mapped + 16, "app_area_head", sizeof("app_area_head")) ||
        (!compressed && memcmp(mapped + WL83_RECORD_SIZE + 16,
                               "app.bin", sizeof("app.bin")))) {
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
        (!compressed && entry != WL83_XIP_BASE + app_offset)) {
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
        /* SDK resources end where the live no-decode NOR tail begins. */
        mapped_size = vm_start - flash_base;
        mapping->raw_address = WL83_XIP_BASE + mapped_size;
        mapping->raw_offset = vm_start;
        mapping->raw_size = nor_size - vm_start;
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
    if (!boot && !mapping->raw_size) {
        error_setg(errp, "wl83-nor: nor-tail requires an SDK VM record");
        return 0;
    }
    if (compressed && (boot || sdram)) {
        unpacked = wl83_nor_unpack_sdram(mapped + app_offset, app_size, entry,
                                         sdram_base, sdram_size, errp);
        if (!unpacked) {
            return 0;
        }
    }
    if (boot) {
        if (unpacked) {
            rom_add_blob_fixed("wl83-nor.sdram", g_bytes_get_data(unpacked, NULL),
                               g_bytes_get_size(unpacked), entry);
        }
        rom_add_blob_fixed("wl83-nor.xip", mapped, mapped_size, WL83_XIP_BASE);
    }
    if (sdram) {
        *sdram = g_steal_pointer(&unpacked);
    }
    if (xip) {
        g_autoptr(GBytes) decoded = g_bytes_new_take(g_steal_pointer(&raw),
                                                     nor_size);

        *xip = g_bytes_new_from_bytes(decoded, flash_base, mapped_size);
    }
    mapping->xip_size = mapped_size;
    return entry;
}
