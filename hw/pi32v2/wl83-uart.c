/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "chardev/char-fe.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/memory.h"
#include "system/reset.h"
#include "system/system.h"
#include "wl83-core.h"
#include "wl83-uart.h"

enum {
    WL83_UART0_BASE = 0x00fc1800,
    WL83_UART1_BASE = 0x00fc1900,
    WL83_UART2_BASE = 0x00fc1a00,
    UART_CON0 = 0x00,
    UART_CON1 = 0x04,
    UART_CON2 = 0x08,
    UART_BAUD = 0x0c,
    UART_BUF = 0x10,
    UART_OTCNT = 0x14,
    UART_TXADR = 0x18,
    UART_TXCNT = 0x1c,
    UART_RXSADR = 0x20,
    UART_RXEADR = 0x24,
    UART_RXCNT = 0x28,
    UART_HRXCNT = 0x2c,
    UART_TX_ENABLE = 1 << 0,
    UART_RX_ENABLE = 1 << 1,
    UART_TX_IRQ_ENABLE = 1 << 2,
    UART_RX_IRQ_ENABLE = 1 << 3,
    UART_OT_IRQ_ENABLE = 1 << 5,
    UART_RX_DMA_ENABLE = 1 << 6,
    UART_RX_LATCH = 1 << 7,
    UART_RX_LATCHED = 1 << 8,
    UART_OT_CLEAR = 1 << 10,
    UART_OT_PENDING = 1 << 11,
    UART_RX_CLEAR = 1 << 12,
    UART_TX_CLEAR = 1 << 13,
    UART_RX_PENDING = 1 << 14,
    UART_TX_PENDING = 1 << 15,
    UART_RX_DIRECT = 1 << 5,
    UART_CON2_NINE_BITS = 1 << 0,
    UART_CON2_CHECK_ENABLE = 1 << 3,
    UART_CON2_CHECK_MODE = 3 << 4,
    UART_CON2_CHECK_CLEAR = 1 << 7,
    UART_CON2_SMARTCARD = 1 << 9,
    UART1_CON2_CONFIG = UART_CON2_NINE_BITS | UART_CON2_CHECK_ENABLE |
                       UART_CON2_CHECK_MODE | UART_CON2_SMARTCARD,
    /* The SDK UART network driver budgets 24 idle counter ticks per us. */
    UART_OT_CLOCK_HZ = 24000000,
};

typedef struct WL83UART {
    MemoryRegion iomem;
    CharFrontend chr;
    CPUState *irq_cpu;
    hwaddr base;
    unsigned index;
    uint32_t otcnt;
    uint32_t txadr;
    uint32_t rxsadr, rxeadr, rxcnt;
    uint32_t rx_pos, rx_received, hrxcnt;
    QEMUTimer *rx_timer;
    uint16_t con0;
    uint16_t con1;
    uint16_t con2;
    uint16_t baud;
    uint8_t rx_byte;
    bool rx_full;
    bool rx_dma_fault;
} WL83UART;

static void wl83_uart_update_irq(WL83UART *s)
{
    const uint16_t rx_active = UART_RX_ENABLE | UART_RX_IRQ_ENABLE |
                               UART_RX_PENDING;
    const uint16_t tx_active = UART_TX_IRQ_ENABLE | UART_TX_PENDING;
    bool level = (s->con0 & rx_active) == rx_active;

    if (s->index == 2) {
        const uint16_t dma_active = rx_active | UART_RX_DMA_ENABLE;
        const uint16_t ot_active = UART_RX_ENABLE | UART_RX_DMA_ENABLE |
                                   UART_OT_IRQ_ENABLE | UART_OT_PENDING;

        level = (s->con0 & dma_active) == dma_active ||
                (s->con0 & ot_active) == ot_active;
        level |= (s->con0 & tx_active) == tx_active;
    }
    if (s->irq_cpu) {
        wl83_core_set_uart_irq(s->irq_cpu, s->index, level);
    }
}

static int wl83_uart_can_receive(void *opaque)
{
    WL83UART *s = opaque;

    if (s->index == 2) {
        const uint16_t enable = UART_RX_ENABLE | UART_RX_DMA_ENABLE;
        uint32_t capacity;

        if ((s->con0 & enable) != enable ||
            (s->con0 & (UART_RX_PENDING | UART_OT_PENDING)) ||
            s->rxeadr <= s->rxsadr || s->rx_dma_fault) {
            return 0;
        }
        capacity = s->rxeadr - s->rxsadr;
        if (s->rxcnt) {
            capacity = MIN(capacity, s->rxcnt);
        }
        return s->rx_received < capacity ?
               MIN(capacity - s->rx_received, INT_MAX) : 0;
    }

    /* The guest acknowledges the interrupt before reading the latched byte. */
    return s->index == 1 && (s->con0 & UART_RX_ENABLE) &&
           (s->con1 & UART_RX_DIRECT) &&
           !(s->con0 & UART_RX_PENDING) && !s->rx_full;
}

static void wl83_uart_accept_input(WL83UART *s)
{
    if (s->irq_cpu && wl83_uart_can_receive(s)) {
        qemu_chr_fe_accept_input(&s->chr);
    }
}

static void wl83_uart_rx_idle(void *opaque)
{
    WL83UART *s = opaque;

    s->con0 |= UART_OT_PENDING;
    wl83_uart_update_irq(s);
}

static void wl83_uart_receive_dma(WL83UART *s, const uint8_t *buf, size_t size)
{
    const MemTxAttrs attrs = { .memory = true };
    uint32_t capacity = s->rxeadr - s->rxsadr;

    while (size) {
        uint32_t address = s->rxsadr + s->rx_pos;
        size_t chunk = MIN(size, capacity - s->rx_pos);

        if (dma_memory_write(&address_space_memory, address, buf, chunk, attrs)
            != MEMTX_OK) {
            s->rx_dma_fault = true;
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-uart2: invalid RX DMA range 0x%x + 0x%zx\n",
                          address, chunk);
            break;
        }
        s->rx_pos += chunk;
        if (s->rx_pos == capacity) {
            s->rx_pos = 0;
        }
        s->rx_received += chunk;
        buf += chunk;
        size -= chunk;
    }
    if (s->rxcnt && s->rx_received >= s->rxcnt) {
        s->con0 |= UART_RX_PENDING;
    }
    if (s->rx_received && s->otcnt) {
        uint64_t ns = muldiv64(s->otcnt, NANOSECONDS_PER_SECOND,
                               UART_OT_CLOCK_HZ);

        timer_mod_ns(s->rx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns);
    }
    wl83_uart_update_irq(s);
}

static void wl83_uart_receive(void *opaque, const uint8_t *buf, int size)
{
    WL83UART *s = opaque;

    if (s->index == 2) {
        wl83_uart_receive_dma(s, buf, size);
        return;
    }
    s->rx_byte = buf[0];
    s->rx_full = true;
    s->con0 |= UART_RX_PENDING;
    wl83_uart_update_irq(s);
}

static MemTxResult wl83_uart_transmit_dma(WL83UART *s, uint16_t bytes)
{
    const MemTxAttrs attrs = { .memory = true };
    g_autofree uint8_t *data = NULL;

    if (!(s->con0 & UART_TX_ENABLE) || !bytes ||
        (s->con0 & UART_TX_PENDING)) {
        qemu_log_mask(LOG_UNIMP, "wl83-uart2: unsupported TX DMA state\n");
        return MEMTX_ERROR;
    }
    data = g_malloc(bytes);
    if (dma_memory_read(&address_space_memory, s->txadr, data, bytes, attrs)
        != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-uart2: invalid TX DMA range 0x%x + 0x%x\n",
                      s->txadr, bytes);
        return MEMTX_ERROR;
    }
    qemu_chr_fe_write_all(&s->chr, data, bytes);
    /* Match the debug machine's immediate completion of polled TX. */
    s->con0 |= UART_TX_PENDING;
    wl83_uart_update_irq(s);
    return MEMTX_OK;
}

static MemTxResult wl83_uart_read(void *opaque, hwaddr addr, uint64_t *value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83UART *s = opaque;

    if (s->index == 2) {
        switch (addr) {
        case UART_OTCNT:
            *value = s->otcnt;
            return MEMTX_OK;
        case UART_TXADR:
            *value = s->txadr;
            return MEMTX_OK;
        case UART_RXSADR:
            *value = s->rxsadr;
            return MEMTX_OK;
        case UART_RXEADR:
            *value = s->rxeadr;
            return MEMTX_OK;
        case UART_RXCNT:
            *value = s->rxcnt;
            return MEMTX_OK;
        case UART_HRXCNT:
            *value = s->hrxcnt;
            return MEMTX_OK;
        }
    }
    switch (addr) {
    case UART_CON0:
        *value = s->con0;
        return MEMTX_OK;
    case UART_CON1:
        if (s->irq_cpu) {
            *value = s->con1;
            return MEMTX_OK;
        }
        break;
    case UART_CON2:
        if (s->irq_cpu) {
            *value = s->con2;
            return MEMTX_OK;
        }
        break;
    case UART_BAUD:
        *value = s->baud;
        return MEMTX_OK;
    case UART_BUF:
        if (s->index == 1) {
            *value = s->rx_byte;
            s->rx_full = false;
            wl83_uart_accept_input(s);
            return MEMTX_OK;
        }
        break;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-uart: unsupported read at 0x%" HWADDR_PRIx
                  "\n", s->base + addr);
    return MEMTX_ERROR;
}

static void wl83_uart_reconfigure_rx(WL83UART *s)
{
    timer_del(s->rx_timer);
    s->rx_pos = 0;
    s->rx_received = 0;
    s->hrxcnt = 0;
    s->rx_dma_fault = false;
    wl83_uart_accept_input(s);
}

static MemTxResult wl83_uart_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    WL83UART *s = opaque;
    uint8_t byte = value;

    if (s->index == 2) {
        switch (addr) {
        case UART_OTCNT:
            s->otcnt = value;
            if (!s->otcnt) {
                timer_del(s->rx_timer);
            }
            return MEMTX_OK;
        case UART_TXADR:
            s->txadr = value;
            return MEMTX_OK;
        case UART_TXCNT:
            return wl83_uart_transmit_dma(s, value);
        case UART_RXSADR:
            s->rxsadr = value;
            wl83_uart_reconfigure_rx(s);
            return MEMTX_OK;
        case UART_RXEADR:
            s->rxeadr = value;
            wl83_uart_reconfigure_rx(s);
            return MEMTX_OK;
        case UART_RXCNT:
            s->rxcnt = value;
            wl83_uart_accept_input(s);
            return MEMTX_OK;
        }
    }
    switch (addr) {
    case UART_CON0: {
        uint16_t command_mask = UART_TX_PENDING | UART_TX_CLEAR;
        uint16_t pending = s->con0 & UART_TX_PENDING;

        if ((s->con2 & UART_CON2_SMARTCARD) && (value & UART_RX_DMA_ENABLE)) {
            break;
        }
        if (value & UART_TX_CLEAR) {
            pending = 0;
        }
        if (s->irq_cpu) {
            command_mask |= UART_RX_PENDING | UART_RX_CLEAR;
            if (!(value & UART_RX_CLEAR)) {
                pending |= s->con0 & UART_RX_PENDING;
            }
        }
        if (s->index == 2) {
            command_mask |= UART_OT_CLEAR | UART_OT_PENDING |
                            UART_RX_LATCH | UART_RX_LATCHED;
            if (!(value & UART_OT_CLEAR)) {
                pending |= s->con0 & UART_OT_PENDING;
            }
            if (value & UART_RX_LATCH) {
                /* The driver acknowledges both events before reading HRXCNT. */
                s->hrxcnt = s->rx_received;
                s->rx_received = 0;
                timer_del(s->rx_timer);
                pending |= UART_RX_LATCHED;
            } else if (!(value & (UART_RX_CLEAR | UART_OT_CLEAR))) {
                pending |= s->con0 & UART_RX_LATCHED;
            }
            if (!(value & UART_RX_ENABLE) || !(value & UART_RX_DMA_ENABLE)) {
                timer_del(s->rx_timer);
            }
        }
        s->con0 = (value & ~command_mask) | pending;
        wl83_uart_update_irq(s);
        wl83_uart_accept_input(s);
        return MEMTX_OK;
    }
    case UART_CON1:
        /* U-Boot clears UART0 CON1 after disabling the console. */
        if (s->irq_cpu || !value) {
            s->con1 = s->index == 2 ? value & ~0x3000 : value;
            wl83_uart_accept_input(s);
            return MEMTX_OK;
        }
        break;
    case UART_CON2:
        if (s->index == 1 &&
            !(value & ~(UART1_CON2_CONFIG | UART_CON2_CHECK_CLEAR))) {
            if ((value & UART_CON2_SMARTCARD) &&
                (s->con0 & UART_RX_DMA_ENABLE)) {
                break;
            }
            /* The byte chardev carries frames without parity or line errors. */
            s->con2 = value & UART1_CON2_CONFIG;
            return MEMTX_OK;
        }
        if (s->index == 2 && !value) {
            return MEMTX_OK;
        }
        break;
    case UART_BAUD:
        s->baud = value;
        return MEMTX_OK;
    case UART_BUF:
        if (s->con0 & UART_TX_ENABLE) {
            qemu_chr_fe_write_all(&s->chr, &byte, 1);
            /* The ELF debug machine completes polled transmissions immediately. */
            s->con0 |= UART_TX_PENDING;
            wl83_uart_update_irq(s);
        }
        return MEMTX_OK;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-uart: unsupported write at 0x%" HWADDR_PRIx
                  "\n", s->base + addr);
    return MEMTX_ERROR;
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
    s->con1 = 0;
    s->con2 = 0;
    s->baud = 0;
    s->rx_byte = 0;
    s->rx_full = false;
    s->otcnt = 0;
    s->txadr = 0;
    s->rxsadr = 0;
    s->rxeadr = 0;
    s->rxcnt = 0;
    if (s->rx_timer) {
        wl83_uart_reconfigure_rx(s);
    }
    wl83_uart_update_irq(s);
}

static void wl83_uart_init_port(hwaddr base, unsigned index, const char *name,
                                CPUState *irq_cpu)
{
    WL83UART *s = g_new0(WL83UART, 1);

    s->irq_cpu = irq_cpu;
    s->base = base;
    s->index = index;
    qemu_chr_fe_init(&s->chr, serial_hd(index), &error_fatal);
    if (index == 2) {
        s->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wl83_uart_rx_idle, s);
    }
    if (irq_cpu) {
        qemu_chr_fe_set_handlers(&s->chr, wl83_uart_can_receive,
                                 wl83_uart_receive, NULL, NULL, s, NULL, true);
    }
    memory_region_init_io(&s->iomem, NULL, &wl83_uart_ops, s, name, 0x100);
    memory_region_add_subregion(get_system_memory(), base, &s->iomem);
    qemu_register_reset(wl83_uart_reset, s);
}

void wl83_uart_init(CPUState *boot_cpu)
{
    wl83_uart_init_port(WL83_UART0_BASE, 0, "wl83-uart0", NULL);
    wl83_uart_init_port(WL83_UART1_BASE, 1, "wl83-uart1", boot_cpu);
    wl83_uart_init_port(WL83_UART2_BASE, 2, "wl83-uart2", boot_cpu);
}
