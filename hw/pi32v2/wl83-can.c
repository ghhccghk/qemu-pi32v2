/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/net/can/can_sja1000.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/reset.h"
#include "wl83-can.h"
#include "wl83-core.h"

enum {
    WL83_CAN_BASE       = 0x00fc4600,
    WL83_CAN_DMA_BASE   = 0x00fc4700,
    WL83_CAN_BAUDH      = 30,
    WL83_CAN_ENHANCED   = BIT(7),
    WL83_CAN_CONFIG     = BIT(0),
    WL83_CAN_RX_READY   = BIT(0),
    WL83_CAN_TX_READY   = BIT(2) | BIT(3),
    WL83_CAN_RELEASE_RX = BIT(2),
    WL83_CAN_BASIC_RX   = 20,

    WL83_CAN_DMA_CON    = 0,
    WL83_CAN_DMA_ADR    = 4,
    WL83_CAN_DMA_RXCNT  = 8,
    WL83_CAN_DMA_HRCNT  = 12,
    WL83_CAN_DMA_ENABLE = BIT(0),
    WL83_CAN_DMA_IRQ    = BIT(5),
    WL83_CAN_DMA_ACK    = BIT(6),
    WL83_CAN_DMA_RECORD = 16,
};

typedef struct WL83CAN {
    CanSJA1000State core;
    CPUState *cpu;
    MemoryRegion regs;
    MemoryRegion dma;
    uint8_t btime[2];
    uint8_t baudh;
    uint32_t dma_con;
    uint32_t dma_addr;
    uint32_t dma_limit;
    uint32_t dma_count;
    bool dma_done;
} WL83CAN;

static const MemTxAttrs wl83_can_dma_attrs = { .memory = true };

static bool wl83_can_enhanced(WL83CAN *s)
{
    return s->core.clock & WL83_CAN_ENHANCED;
}

static bool wl83_can_config(WL83CAN *s)
{
    return (wl83_can_enhanced(s) ? s->core.mode : s->core.control) &
           WL83_CAN_CONFIG;
}

static void wl83_can_update_irq(WL83CAN *s)
{
    CanSJA1000State *core = &s->core;
    bool irq = wl83_can_enhanced(s) ? core->interrupt_en & core->interrupt_pel :
                                  (core->control >> 1) & core->interrupt_bas;

    irq |= s->dma_done && (s->dma_con & WL83_CAN_DMA_IRQ);
    wl83_core_set_can_irq(s->cpu, irq && !wl83_can_config(s));
}

static void wl83_can_flush(WL83CAN *s)
{
    s->core.rx_ptr = 0;
    s->core.rxbuf_start = 0;
    s->core.rx_cnt = 0;
    s->core.rxmsg_cnt = 0;
    s->core.status_pel = WL83_CAN_TX_READY;
    s->core.status_bas = WL83_CAN_TX_READY;
    s->core.interrupt_pel = 0;
    s->core.interrupt_bas = 0;
}

static void wl83_can_dma_receive(WL83CAN *s)
{
    CanSJA1000State *core = &s->core;
    unsigned first = wl83_can_enhanced(s) ? SJA_FRM : WL83_CAN_BASIC_RX;

    while ((s->dma_con & WL83_CAN_DMA_ENABLE) && core->rxmsg_cnt &&
           !s->dma_done && s->dma_count < s->dma_limit) {
        uint8_t record[WL83_CAN_DMA_RECORD] = { 0 };
        hwaddr addr = s->dma_addr + (hwaddr)s->dma_count * sizeof(record);
        unsigned header, length;
        bool remote;

        record[0] = can_sja_mem_read(core, first, 1);
        record[1] = can_sja_mem_read(core, first + 1, 1);
        if (wl83_can_enhanced(s)) {
            header = record[0] & 0x80 ? 5 : 3;
            remote = record[0] & 0x40;
            length = record[0] & 0x0f;
        } else {
            header = 2;
            remote = record[1] & 0x10;
            length = record[1] & 0x0f;
        }
        for (unsigned i = 2; i < header + (remote ? 0 : length); i++) {
            record[i] = can_sja_mem_read(core, first + i, 1);
        }
        if (addr > UINT32_MAX - sizeof(record) + 1 ||
            dma_memory_write(&address_space_memory, addr, record,
                             sizeof(record), wl83_can_dma_attrs)
                != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-can: RX DMA failed at 0x%" HWADDR_PRIx "\n",
                          addr);
            s->dma_con &= ~WL83_CAN_DMA_ENABLE;
            break;
        }

        can_sja_mem_write(core, SJA_CMR, WL83_CAN_RELEASE_RX, 1);
        s->dma_count++;
        s->dma_done = s->dma_count == s->dma_limit;
    }
    wl83_can_update_irq(s);
}

static ssize_t wl83_can_receive(CanBusClientState *client,
                                const qemu_can_frame *frames, size_t count)
{
    CanSJA1000State *core = container_of(client, CanSJA1000State, bus_client);
    WL83CAN *s = container_of(core, WL83CAN, core);
    size_t accepted = 0;

    for (size_t i = 0; i < count; i++) {
        if (!wl83_can_enhanced(s) &&
            (((frames[i].can_id >> 3) ^ core->code) & (uint8_t)~core->mask)) {
            continue;
        }
        if (can_sja_receive(client, &frames[i], 1) > 0) {
            accepted++;
            wl83_can_dma_receive(s);
        }
    }
    return accepted;
}

static CanBusClientInfo wl83_can_bus_client = {
    .can_receive = can_sja_can_receive,
    .receive = wl83_can_receive,
};

static uint64_t wl83_can_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83CAN *s = opaque;
    unsigned reg = addr / 4;
    uint64_t value;

    switch (reg) {
    case SJA_BTR0:
    case SJA_BTR1:
        return s->btime[reg - SJA_BTR0];
    case SJA_ECC:
        /* There are no bus errors on the frame-level transport. */
        return 0;
    case SJA_RMC:
        if (wl83_can_enhanced(s)) {
            return s->core.rxmsg_cnt;
        }
        break;
    case WL83_CAN_BAUDH:
        return s->baudh;
    }

    value = can_sja_mem_read(&s->core, reg, 1);
    if (reg == SJA_IR) {
        wl83_can_update_irq(s);
    }
    if (reg == SJA_SR && s->dma_done && !(s->dma_con & WL83_CAN_DMA_IRQ)) {
        value |= WL83_CAN_RX_READY;
    }
    return value;
}

static void wl83_can_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    WL83CAN *s = opaque;
    unsigned reg = addr / 4;

    switch (reg) {
    case SJA_MOD:
        if (!wl83_can_config(s) && (value & WL83_CAN_CONFIG)) {
            wl83_can_flush(s);
        }
        break;
    case SJA_CDR:
        if ((s->core.clock ^ value) & WL83_CAN_ENHANCED) {
            /* The SDK changes mode while the controller is in configuration. */
            s->core.control |= WL83_CAN_CONFIG;
            s->core.mode |= WL83_CAN_CONFIG;
            wl83_can_flush(s);
        }
        break;
    case SJA_BTR0:
    case SJA_BTR1:
        s->btime[reg - SJA_BTR0] = value;
        return;
    case WL83_CAN_BAUDH:
        s->baudh = value;
        return;
    case SJA_CMR:
        if ((value & WL83_CAN_RELEASE_RX) &&
            !(s->dma_con & WL83_CAN_DMA_IRQ)) {
            s->dma_done = false;
        }
        break;
    }
    can_sja_mem_write(&s->core, reg, value, 1);
    wl83_can_update_irq(s);
}

static uint64_t wl83_can_dma_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83CAN *s = opaque;

    switch (addr) {
    case WL83_CAN_DMA_CON:
        return s->dma_con;
    case WL83_CAN_DMA_ADR:
        return s->dma_addr;
    case WL83_CAN_DMA_RXCNT:
        return s->dma_limit;
    case WL83_CAN_DMA_HRCNT:
        return s->dma_count;
    default:
        g_assert_not_reached();
    }
}

static void wl83_can_dma_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    WL83CAN *s = opaque;

    switch (addr) {
    case WL83_CAN_DMA_CON:
        s->dma_con = value & (WL83_CAN_DMA_ENABLE | WL83_CAN_DMA_IRQ);
        if (value & WL83_CAN_DMA_ACK) {
            s->dma_done = false;
        }
        break;
    case WL83_CAN_DMA_ADR:
        s->dma_addr = value;
        return;
    case WL83_CAN_DMA_RXCNT:
        s->dma_limit = value;
        s->dma_count = 0;
        s->dma_done = false;
        break;
    case WL83_CAN_DMA_HRCNT:
        return;
    }
    wl83_can_dma_receive(s);
}

static const MemoryRegionOps wl83_can_ops = {
    .read = wl83_can_read,
    .write = wl83_can_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps wl83_can_dma_ops = {
    .read = wl83_can_dma_read,
    .write = wl83_can_dma_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_can_reset(void *opaque)
{
    WL83CAN *s = opaque;

    /* Preserve the CAN bus client and reset all controller registers. */
    memset(&s->core, 0, offsetof(CanSJA1000State, irq));
    can_sja_hardware_reset(&s->core);
    wl83_can_flush(s);
    memset(s->btime, 0, sizeof(s->btime));
    s->baudh = 0;
    s->dma_con = 0;
    s->dma_addr = 0;
    s->dma_limit = 0;
    s->dma_count = 0;
    s->dma_done = false;
    wl83_can_update_irq(s);
}

void wl83_can_init(CPUState *cpu, CanBusState *bus)
{
    WL83CAN *s = g_new0(WL83CAN, 1);
    MemoryRegion *memory = get_system_memory();

    s->cpu = cpu;
    s->core.bus_client.info = &wl83_can_bus_client;
    if (bus) {
        can_bus_insert_client(bus, &s->core.bus_client);
    }
    memory_region_init_io(&s->regs, NULL, &wl83_can_ops, s, "wl83-can", 0x80);
    memory_region_add_subregion(memory, WL83_CAN_BASE, &s->regs);
    memory_region_init_io(&s->dma, NULL, &wl83_can_dma_ops, s,
                          "wl83-can-dma", 0x10);
    memory_region_add_subregion(memory, WL83_CAN_DMA_BASE, &s->dma);
    qemu_register_reset(wl83_can_reset, s);
}
