/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/sysbus.h"
#include "hw/i2c/i2c.h"
#include "qemu/module.h"
#include "trace/trace-hw_pi32v2.h"
#include "wl83-iic.h"

#define TYPE_WL83_IIC "wl83-iic"
OBJECT_DECLARE_SIMPLE_TYPE(WL83IIC, WL83_IIC)

#define IIC_BASE       0x00fc2000
#define IIC_STRIDE     0x100
#define IIC_COUNT      3

#define IIC_CON        0x00
#define IIC_PND        0x04
#define IIC_TX_BUF     0x08
#define IIC_TASK       0x0c
#define IIC_RX_BUF     0x10
#define IIC_ADDR       0x14
#define IIC_BAUD       0x18
#define IIC_TSU        0x1c
#define IIC_THD        0x20

#define IIC_PIO_BUF    0x04
#define IIC_PIO_BAUD   0x08
#define IIC_PIO_ENABLE BIT(0)
#define IIC_PIO_START  BIT(2)
#define IIC_PIO_STOP   BIT(3)
#define IIC_PIO_NACK   BIT(10)
#define IIC_PIO_CLEAR  BIT(13)
#define IIC_PIO_DONE   BIT(15)
#define IIC_PIO_CON_MASK (IIC_PIO_ENABLE | IIC_PIO_START | IIC_PIO_STOP | \
                          IIC_PIO_NACK)
/* The SDK writes these bits at open and bit 8 after a TX with STOP. */
#define IIC_PIO_STOP_STROBE BIT(8)
#define IIC_PIO_OPEN_STROBES (IIC_PIO_STOP_STROBE | BIT(12))

#define IIC_ENABLE     BIT(1)
#define IIC_CON_MASK   (BIT(0) | IIC_ENABLE | (3 << 3))
#define IIC_PND_MASK   (0x1ffu << 20)
#define IIC_PND_CLEAR  (IIC_PND_MASK >> 10)
#define IIC_TASK_DONE  BIT(20)
#define IIC_RESTART    BIT(21)
#define IIC_STOP       BIT(22)
#define IIC_RXACK      BIT(23)
#define IIC_RXNACK     BIT(24)
#define IIC_RX_DONE    BIT(26)
#define IIC_TX_LOAD    BIT(27)
#define IIC_RX_LOAD    BIT(28)

enum {
    IIC_TASK_START = 1,
    IIC_TASK_SEND = 2,
    IIC_TASK_STOP = 5,
    IIC_TASK_RECV_ACK = 8,
    IIC_TASK_RECV_NACK = 9,
};

typedef struct WL83IICPio {
    I2CBus *bus;
    uint32_t con;
    uint8_t buf;
    uint8_t baud;
    uint8_t address;
    bool read_transfer;
    bool sent_stop;
    bool done;
} WL83IICPio;

struct WL83IIC {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    I2CBus *bus;
    uint32_t regs[IIC_THD / 4 + 1];
    WL83IICPio pio[IIC_COUNT - 1];
    uint8_t active_address;
    bool read_transfer;
    bool selected;
};

static MemTxResult wl83_iic_unsupported(const char *op, hwaddr offset,
                                        uint64_t value)
{
    qemu_log_mask(LOG_UNIMP, TYPE_WL83_IIC ": %s at 0x%08" HWADDR_PRIx
                  " value=0x%" PRIx64 "\n", op, IIC_BASE + offset, value);
    return MEMTX_ERROR;
}

static MemTxResult wl83_iic_task(WL83IIC *s, uint32_t task)
{
    uint32_t *pending = &s->regs[IIC_PND / 4];
    uint8_t address = s->regs[IIC_ADDR / 4];
    bool busy = i2c_bus_busy(s->bus);
    uint32_t events = IIC_TASK_DONE;

    if (!(s->regs[IIC_CON / 4] & IIC_ENABLE)) {
        return wl83_iic_unsupported("task while disabled", IIC_TASK, task);
    }

    switch (task) {
    case IIC_TASK_START:
        /* QEMU retains the selected peripheral across a repeated START. */
        if (busy && (address >> 1) != s->active_address) {
            return wl83_iic_unsupported("readdress on restart", IIC_TASK,
                                        address);
        }
        s->active_address = address >> 1;
        s->read_transfer = address & 1;
        s->selected = !i2c_start_transfer(s->bus, s->active_address,
                                          s->read_transfer);
        events |= IIC_TX_LOAD | (busy ? IIC_RESTART : 0);
        events |= s->selected ? IIC_RXACK : IIC_RXNACK;
        break;
    case IIC_TASK_SEND:
        events |= IIC_TX_LOAD;
        events |= s->selected && !s->read_transfer &&
                  !i2c_send(s->bus, s->regs[IIC_TX_BUF / 4]) ?
                  IIC_RXACK : IIC_RXNACK;
        break;
    case IIC_TASK_STOP:
        i2c_end_transfer(s->bus);
        s->selected = false;
        events |= IIC_STOP;
        break;
    case IIC_TASK_RECV_ACK:
    case IIC_TASK_RECV_NACK:
        if (!s->selected || !s->read_transfer) {
            return wl83_iic_unsupported("receive without read transfer",
                                        IIC_TASK, task);
        }
        s->regs[IIC_RX_BUF / 4] = i2c_recv(s->bus);
        if (task == IIC_TASK_RECV_NACK) {
            i2c_nack(s->bus);
        }
        events |= IIC_RX_LOAD | IIC_RX_DONE;
        break;
    default:
        return wl83_iic_unsupported("unknown task", IIC_TASK, task);
    }

    s->regs[IIC_TASK / 4] = task;
    *pending |= events;
    trace_wl83_iic_task(task, address, *pending);
    return MEMTX_OK;
}

static MemTxResult wl83_iic_pio_control(WL83IICPio *pio, hwaddr offset,
                                        uint32_t value)
{
    uint32_t strobes = value & IIC_PIO_OPEN_STROBES;
    uint32_t con = value & IIC_PIO_CON_MASK;

    if (value & ~(IIC_PIO_CON_MASK | IIC_PIO_DONE | IIC_PIO_CLEAR |
                  IIC_PIO_OPEN_STROBES)) {
        return wl83_iic_unsupported("PIO configuration", offset, value);
    }

    if (strobes) {
        bool opening = strobes == IIC_PIO_OPEN_STROBES &&
                       !con && (value & IIC_PIO_CLEAR);
        bool after_stop = strobes == IIC_PIO_STOP_STROBE &&
                          pio->sent_stop && (con & IIC_PIO_STOP);

        if (!opening && !after_stop) {
            return wl83_iic_unsupported("PIO control strobe", offset, value);
        }
        trace_wl83_iic_pio_strobe(offset / IIC_STRIDE, strobes);
        pio->sent_stop = false;
    }
    if (!(con & IIC_PIO_ENABLE)) {
        i2c_end_transfer(pio->bus);
        pio->sent_stop = false;
    }
    if (value & IIC_PIO_CLEAR) {
        pio->done = false;
    }
    pio->con = con;
    return MEMTX_OK;
}

static MemTxResult wl83_iic_pio_transfer(WL83IICPio *pio, hwaddr offset,
                                         uint32_t value)
{
    bool start = pio->con & IIC_PIO_START;
    bool stop = pio->con & IIC_PIO_STOP;
    bool busy = i2c_bus_busy(pio->bus);
    uint8_t byte = value;

    if (!(pio->con & IIC_PIO_ENABLE) || pio->done || value > UINT8_MAX ||
        (start && stop)) {
        return wl83_iic_unsupported("PIO BUF configuration", offset, value);
    }

    if (start) {
        if (busy && (byte >> 1) != pio->address) {
            return wl83_iic_unsupported("PIO readdress on restart", offset,
                                        value);
        }
        pio->address = byte >> 1;
        pio->read_transfer = byte & 1;
        if (i2c_start_transfer(pio->bus, pio->address, pio->read_transfer)) {
            /*
             * The SDK only tests completion. The AC792N completion and
             * status after a target NACK have yet to be verified.
             */
            return wl83_iic_unsupported("PIO address NACK", offset, value);
        }
    } else if (!busy) {
        return wl83_iic_unsupported("PIO BUF without address", offset, value);
    } else if (pio->read_transfer) {
        if (byte != UINT8_MAX) {
            return wl83_iic_unsupported("PIO receive trigger", offset, value);
        }
        byte = i2c_recv(pio->bus);
        if (pio->con & IIC_PIO_NACK) {
            i2c_nack(pio->bus);
        }
    } else if (i2c_send(pio->bus, byte)) {
        return wl83_iic_unsupported("PIO data NACK", offset, value);
    }

    if (stop) {
        i2c_end_transfer(pio->bus);
    }
    pio->sent_stop = stop && !pio->read_transfer;
    pio->buf = byte;
    pio->done = true;
    trace_wl83_iic_pio_done(offset / IIC_STRIDE, pio->con, byte);
    return MEMTX_OK;
}

static MemTxResult wl83_iic_pio_read(const WL83IICPio *pio, hwaddr offset,
                                     uint64_t *value)
{
    switch (offset % IIC_STRIDE) {
    case IIC_CON:
        *value = pio->con | (pio->done ? IIC_PIO_DONE : 0);
        return MEMTX_OK;
    case IIC_PIO_BUF:
        *value = pio->buf;
        return MEMTX_OK;
    case IIC_PIO_BAUD:
        *value = pio->baud;
        return MEMTX_OK;
    }
    return wl83_iic_unsupported("read", offset, 0);
}

static MemTxResult wl83_iic_read(void *opaque, hwaddr offset, uint64_t *value,
                                 unsigned size, MemTxAttrs attrs)
{
    WL83IIC *s = opaque;
    unsigned index = offset / IIC_STRIDE;
    unsigned reg = offset % IIC_STRIDE;

    if (index) {
        return wl83_iic_pio_read(&s->pio[index - 1], offset, value);
    }

    if (reg <= IIC_THD) {
        *value = s->regs[reg / 4];
        return MEMTX_OK;
    }

    return wl83_iic_unsupported("read", offset, 0);
}

static MemTxResult wl83_iic_pio_write(WL83IICPio *pio, hwaddr offset,
                                      uint64_t value)
{
    unsigned reg = offset % IIC_STRIDE;

    switch (reg) {
    case IIC_CON:
        return wl83_iic_pio_control(pio, offset, value);
    case IIC_PIO_BUF:
        return wl83_iic_pio_transfer(pio, offset, value);
    case IIC_PIO_BAUD:
        if (value <= UINT8_MAX) {
            pio->baud = value;
            return MEMTX_OK;
        }
        break;
    }
    return wl83_iic_unsupported("write", offset, value);
}

static MemTxResult wl83_iic_write(void *opaque, hwaddr offset, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83IIC *s = opaque;
    unsigned index = offset / IIC_STRIDE;
    unsigned reg = offset % IIC_STRIDE;
    uint32_t clear;

    if (index) {
        if ((reg == IIC_CON && value <= 1) ||
            (reg == IIC_PIO_BAUD && value == 0)) {
            trace_wl83_iic_init_write(index, reg, value);
        }
        return wl83_iic_pio_write(&s->pio[index - 1], offset, value);
    }

    switch (reg) {
    case IIC_CON:
        if (value & ~(uint64_t)IIC_CON_MASK) {
            return wl83_iic_unsupported("configuration", offset, value);
        }
        if (!(value & IIC_ENABLE)) {
            i2c_end_transfer(s->bus);
            s->selected = false;
        }
        break;
    case IIC_PND:
        /* The SDK reads PND before OR-ing in the write-one-to-clear mask. */
        if (value & ~(uint64_t)(IIC_PND_MASK | IIC_PND_CLEAR)) {
            return wl83_iic_unsupported("pending or IRQ", offset, value);
        }
        clear = (value & IIC_PND_CLEAR) << 10;
        s->regs[IIC_PND / 4] &= ~clear;
        trace_wl83_iic_pending_clear(clear, s->regs[IIC_PND / 4]);
        return MEMTX_OK;
    case IIC_TASK:
        return wl83_iic_task(s, value);
    case IIC_TX_BUF:
    case IIC_ADDR:
        if (value > UINT8_MAX) {
            return wl83_iic_unsupported("byte register write", offset, value);
        }
        break;
    case IIC_BAUD:
    case IIC_TSU:
    case IIC_THD:
        break;
    default:
        return wl83_iic_unsupported("write", offset, value);
    }

    s->regs[reg / 4] = value;
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_iic_ops = {
    .read_with_attrs = wl83_iic_read,
    .write_with_attrs = wl83_iic_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_iic_reset(DeviceState *dev)
{
    WL83IIC *s = WL83_IIC(dev);

    i2c_end_transfer(s->bus);
    memset(s->regs, 0, sizeof(s->regs));
    for (size_t i = 0; i < ARRAY_SIZE(s->pio); i++) {
        I2CBus *bus = s->pio[i].bus;

        i2c_end_transfer(bus);
        s->pio[i] = (WL83IICPio) { .bus = bus };
    }
    s->active_address = 0;
    s->read_transfer = false;
    s->selected = false;
}

static void wl83_iic_instance_init(Object *obj)
{
    WL83IIC *s = WL83_IIC(obj);

    s->bus = i2c_init_bus(DEVICE(obj), "wl83-iic0");
    s->pio[0].bus = i2c_init_bus(DEVICE(obj), "wl83-iic1");
    s->pio[1].bus = i2c_init_bus(DEVICE(obj), "wl83-iic2");
    memory_region_init_io(&s->mmio, obj, &wl83_iic_ops, s, TYPE_WL83_IIC,
                          IIC_STRIDE * IIC_COUNT);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
}

DeviceState *wl83_iic_init(void)
{
    return sysbus_create_simple(TYPE_WL83_IIC, IIC_BASE, NULL);
}

static void wl83_iic_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->user_creatable = false;
    device_class_set_legacy_reset(dc, wl83_iic_reset);
}

static const TypeInfo wl83_iic_types[] = {
    {
        .name = TYPE_WL83_IIC,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(WL83IIC),
        .instance_init = wl83_iic_instance_init,
        .class_init = wl83_iic_class_init,
    },
};

DEFINE_TYPES(wl83_iic_types)
