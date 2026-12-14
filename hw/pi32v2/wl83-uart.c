/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "chardev/char-fe.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "system/system.h"
#include "wl83-uart.h"

enum {
    WL83_UART0_BASE = 0x00fc1800,
    UART_CON0 = 0x00,
    UART_BAUD = 0x0c,
    UART_BUF = 0x10,
    UART_TX_ENABLE = 1 << 0,
    UART_TX_CLEAR = 1 << 13,
    UART_TX_PENDING = 1 << 15,
};

typedef struct WL83UART {
    MemoryRegion iomem;
    CharFrontend chr;
    uint16_t con0;
    uint16_t baud;
} WL83UART;

static MemTxResult wl83_uart_read(void *opaque, hwaddr addr, uint64_t *value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83UART *s = opaque;

    switch (addr) {
    case UART_CON0:
        *value = s->con0;
        return MEMTX_OK;
    case UART_BAUD:
        *value = s->baud;
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-uart0: unsupported read at %#" HWADDR_PRIx
                      "\n", addr + WL83_UART0_BASE);
        return MEMTX_ERROR;
    }
}

static MemTxResult wl83_uart_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    WL83UART *s = opaque;
    uint8_t byte = value;

    switch (addr) {
    case UART_CON0:
        s->con0 = (value & ~(UART_TX_PENDING | UART_TX_CLEAR)) |
                  (value & UART_TX_CLEAR ? 0 : s->con0 & UART_TX_PENDING);
        return MEMTX_OK;
    case UART_BAUD:
        s->baud = value;
        return MEMTX_OK;
    case UART_BUF:
        if (s->con0 & UART_TX_ENABLE) {
            qemu_chr_fe_write_all(&s->chr, &byte, 1);
            /* The ELF debug machine completes polled transmissions immediately. */
            s->con0 |= UART_TX_PENDING;
        }
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-uart0: unsupported write at %#" HWADDR_PRIx
                      "\n", addr + WL83_UART0_BASE);
        return MEMTX_ERROR;
    }
}

static const MemoryRegionOps wl83_uart_ops = {
    .read_with_attrs = wl83_uart_read,
    .write_with_attrs = wl83_uart_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_uart_reset(void *opaque)
{
    WL83UART *s = opaque;

    s->con0 = 0;
    s->baud = 0;
}

void wl83_uart_init(void)
{
    WL83UART *s = g_new0(WL83UART, 1);

    qemu_chr_fe_init(&s->chr, serial_hd(0), &error_fatal);
    memory_region_init_io(&s->iomem, NULL, &wl83_uart_ops, s, "wl83-uart0", 0x100);
    memory_region_add_subregion(get_system_memory(), WL83_UART0_BASE, &s->iomem);
    qemu_register_reset(wl83_uart_reset, s);
}
