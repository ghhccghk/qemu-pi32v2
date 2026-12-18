/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Opt-in IIC test peer. Each 'w' or 'r' begins a transfer and is followed
 * by the expected write or supplied read bytes in hex, e.g. w1234r5678.
 * STOP and repeated START both delimit transfers. Reset rewinds the script.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "hw/core/qdev-properties.h"
#include "hw/i2c/i2c.h"

#define TYPE_WL83_IIC_SCRIPT "wl83-iic-script"
OBJECT_DECLARE_SIMPLE_TYPE(WL83IICScript, WL83_IIC_SCRIPT)

struct WL83IICScript {
    I2CSlave parent_obj;
    char *script;
    size_t pos;
    bool failed;
};

static int script_error(WL83IICScript *s, const char *reason)
{
    if (!s->failed) {
        error_report(TYPE_WL83_IIC_SCRIPT ": %s at offset %zu", reason, s->pos);
        s->failed = true;
    }
    return 1;
}

static int script_event(I2CSlave *slave, enum i2c_event event)
{
    WL83IICScript *s = WL83_IIC_SCRIPT(slave);
    char next = s->script[s->pos];

    if (s->failed) {
        return 1;
    }
    if (event == I2C_FINISH || event == I2C_NACK) {
        return g_ascii_isxdigit(next) ? script_error(s, "short transfer") : 0;
    }
    if ((event == I2C_START_SEND && next == 'w') ||
        (event == I2C_START_RECV && next == 'r')) {
        s->pos++;
        return 0;
    }
    return script_error(s, "unexpected START");
}

static int script_byte(WL83IICScript *s)
{
    const char *p = s->script + s->pos;

    if (s->failed || !g_ascii_isxdigit(*p)) {
        script_error(s, "unexpected byte");
        return -1;
    }
    s->pos += 2;
    return (g_ascii_xdigit_value(p[0]) << 4) | g_ascii_xdigit_value(p[1]);
}

static int script_send(I2CSlave *slave, uint8_t data)
{
    WL83IICScript *s = WL83_IIC_SCRIPT(slave);

    return script_byte(s) == data ? 0 : script_error(s, "write mismatch");
}

static uint8_t script_recv(I2CSlave *slave)
{
    /* The I2C receive callback has no error return. Fail subsequent STARTs. */
    return script_byte(WL83_IIC_SCRIPT(slave));
}

static void script_realize(DeviceState *dev, Error **errp)
{
    WL83IICScript *s = WL83_IIC_SCRIPT(dev);
    const char *p = s->script;

    if (!p || !*p) {
        error_setg(errp, TYPE_WL83_IIC_SCRIPT ": missing script");
        return;
    }
    while (*p) {
        const char *start = p++;

        while (g_ascii_isxdigit(*p)) {
            p++;
        }
        if ((*start != 'w' && *start != 'r') || p == start + 1 ||
            (p - start - 1) % 2) {
            error_setg(errp, TYPE_WL83_IIC_SCRIPT ": invalid transfer at %zu",
                       (size_t)(start - s->script));
            return;
        }
    }
}

static void script_reset(DeviceState *dev)
{
    WL83IICScript *s = WL83_IIC_SCRIPT(dev);

    s->pos = 0;
    s->failed = false;
}

static const Property script_props[] = {
    DEFINE_PROP_STRING("script", WL83IICScript, script),
};

static void script_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(klass);

    dc->realize = script_realize;
    device_class_set_props(dc, script_props);
    device_class_set_legacy_reset(dc, script_reset);
    sc->event = script_event;
    sc->send = script_send;
    sc->recv = script_recv;
}

static const TypeInfo script_types[] = {
    {
        .name = TYPE_WL83_IIC_SCRIPT,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(WL83IICScript),
        .class_init = script_class_init,
    },
};

DEFINE_TYPES(script_types)
