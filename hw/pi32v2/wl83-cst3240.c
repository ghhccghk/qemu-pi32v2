/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/i2c/i2c.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "ui/input.h"
#include "wl83-cst3240.h"
#include "trace/trace-hw_pi32v2.h"

#define TYPE_WL83_CST3240 "wl83-cst3240"
OBJECT_DECLARE_SIMPLE_TYPE(WL83CST3240, WL83_CST3240)

enum {
    CST_INFO = 0xd101,
    CST_NORMAL = 0xd109,
    CST_ID = 0xd204,
    CST_POINT = 0xd000,
    CST_STOP = 0xab,
    CST_POINT_SIZE = 5,
};

typedef enum TouchOp {
    TOUCH_INVALID = -1,
    TOUCH_PRESS,
    TOUCH_MOVE,
    TOUCH_RELEASE,
    TOUCH_WAIT,
} TouchOp;

typedef struct TouchEvent {
    TouchOp op;
    unsigned x, y;
    uint32_t after_ms;
} TouchEvent;

typedef struct TouchSample {
    unsigned x, y;
    bool down;
} TouchSample;

struct WL83CST3240 {
    I2CSlave parent_obj;
    qemu_irq pa03;
    QemuInputHandlerState *handler;
    unsigned width, height;
    bool swap_xy, x_mirror, y_mirror;
    bool ready, normal;
    bool down, input_down;
    unsigned x, y, input_x, input_y;
    int touch_slot;
    bool input_changed;
    GQueue samples;
    TouchSample current;
    bool active;
    bool stop_ready;
    bool info_mode;
    uint16_t command;
    unsigned write_count, read_count;

    GArray *script;
    unsigned script_index;
    QEMUTimer *script_timer;
};

static void cst_next_sample(WL83CST3240 *s)
{
    g_autofree TouchSample *sample = NULL;

    if (!s->normal || !s->ready || s->active) {
        return;
    }
    sample = g_queue_pop_head(&s->samples);
    if (sample) {
        s->current = *sample;
        s->active = true;
        trace_wl83_cst3240_sample(sample->down, sample->x, sample->y);
        qemu_irq_lower(s->pa03);
    }
}

static void cst_submit(WL83CST3240 *s, TouchOp op, unsigned x, unsigned y)
{
    TouchSample *sample;
    bool down = op != TOUCH_RELEASE;

    if (op == TOUCH_WAIT || (op == TOUCH_RELEASE && !s->down) ||
        (op == TOUCH_MOVE && (!s->down || (s->x == x && s->y == y))) ||
        (op == TOUCH_PRESS && s->down)) {
        return;
    }

    if (down) {
        s->x = x;
        s->y = y;
    }
    s->down = down;
    x = s->x_mirror ? s->width - 1 - s->x : s->x;
    y = s->y_mirror ? s->height - 1 - s->y : s->y;

    sample = g_new(TouchSample, 1);
    *sample = (TouchSample) {
        .x = s->swap_xy ? y : x,
        .y = s->swap_xy ? x : y,
        .down = down,
    };
    g_queue_push_tail(&s->samples, sample);
    cst_next_sample(s);
}

static int cst_event(I2CSlave *slave, enum i2c_event event)
{
    WL83CST3240 *s = WL83_CST3240(slave);

    switch (event) {
    case I2C_START_SEND:
        s->write_count = 0;
        s->command = 0;
        return 0;
    case I2C_START_RECV:
        s->read_count = 0;
        if ((s->info_mode && s->command == CST_ID) ||
            (!s->info_mode && s->command == CST_POINT)) {
            return 0;
        }
        return 1;
    case I2C_FINISH:
        if (s->command == CST_POINT && s->read_count == CST_POINT_SIZE) {
            s->stop_ready = true;
        }
        s->read_count = 0;
        return 0;
    case I2C_NACK:
        return 0;
    default:
        return 1;
    }
}

static int cst_send(I2CSlave *slave, uint8_t byte)
{
    WL83CST3240 *s = WL83_CST3240(slave);

    if (s->write_count >= 2) {
        if (s->write_count != 2 || s->command != CST_POINT ||
            byte != CST_STOP) {
            return 1;
        }
        s->write_count++;
        if (s->stop_ready) {
            s->stop_ready = false;
            s->active = false;
            qemu_irq_raise(s->pa03);
            cst_next_sample(s);
        }
        return 0;
    }

    s->command = (s->command << 8) | byte;
    if (++s->write_count == 1) {
        return byte == 0xd0 || byte == 0xd1 || byte == 0xd2 ? 0 : 1;
    }
    switch (s->command) {
    case CST_INFO:
        s->info_mode = true;
        s->normal = false;
        return 0;
    case CST_NORMAL:
        s->info_mode = false;
        s->normal = true;
        cst_next_sample(s);
        return 0;
    case CST_POINT:
    case CST_ID:
        return 0;
    default:
        return 1;
    }
}

static uint8_t cst_recv(I2CSlave *slave)
{
    WL83CST3240 *s = WL83_CST3240(slave);
    TouchSample point = s->current;
    unsigned index = s->read_count++;
    static const uint8_t id[] = { 0x00, 0x00, 0x40, 0x32 };
    uint8_t data[CST_POINT_SIZE] = {
        s->active && point.down ? 0x06 : 0x00,
        point.x >> 4,
        point.y >> 4,
        ((point.x & 15) << 4) | (point.y & 15),
        0x00,
    };

    if (s->command == CST_ID) {
        return index < ARRAY_SIZE(id) ? id[index] : 0xff;
    }
    return index < ARRAY_SIZE(data) ? data[index] : 0xff;
}

static void cst_set_axis(WL83CST3240 *s, InputAxis axis, int64_t value)
{
    int position = CLAMP(value, INPUT_EVENT_ABS_MIN, INPUT_EVENT_ABS_MAX);
    unsigned limit = axis == INPUT_AXIS_X ? s->width : s->height;
    unsigned coord = qemu_input_scale_axis(position, INPUT_EVENT_ABS_MIN,
                                          INPUT_EVENT_ABS_MAX, 0, limit - 1);

    if (axis == INPUT_AXIS_X) {
        s->input_x = coord;
    } else {
        s->input_y = coord;
    }
    s->input_changed = true;
}

static void cst_input_event(DeviceState *dev, QemuConsole *src,
                            QemuInputEvent *evt)
{
    WL83CST3240 *s = WL83_CST3240(dev);

    if (evt->type == INPUT_EVENT_KIND_ABS && s->touch_slot < 0) {
        cst_set_axis(s, evt->abs.axis, evt->abs.value);
    } else if (evt->type == INPUT_EVENT_KIND_BTN && s->touch_slot < 0 &&
               evt->btn.button == INPUT_BUTTON_LEFT) {
        s->input_down = evt->btn.down;
        s->input_changed = true;
    } else if (evt->type == INPUT_EVENT_KIND_MTT) {
        InputMultiTouchEvent *mt = &evt->mtt;

        if (mt->type == INPUT_MULTI_TOUCH_TYPE_BEGIN && s->touch_slot < 0) {
            s->touch_slot = mt->slot;
            s->input_down = true;
            s->input_changed = true;
        } else if (s->touch_slot == mt->slot) {
            if (mt->type == INPUT_MULTI_TOUCH_TYPE_DATA) {
                cst_set_axis(s, mt->axis, mt->value);
            } else if (mt->type == INPUT_MULTI_TOUCH_TYPE_END ||
                       mt->type == INPUT_MULTI_TOUCH_TYPE_CANCEL) {
                s->touch_slot = -1;
                s->input_down = false;
                s->input_changed = true;
            }
        }
    }
}

static void cst_input_sync(DeviceState *dev)
{
    WL83CST3240 *s = WL83_CST3240(dev);
    TouchOp op;

    if (!s->input_changed) {
        return;
    }
    s->input_changed = false;
    if (s->input_down) {
        op = s->down ? TOUCH_MOVE : TOUCH_PRESS;
    } else {
        op = TOUCH_RELEASE;
    }
    cst_submit(s, op, s->input_x, s->input_y);
}

static const QemuInputHandler cst_handler = {
    .name = "AC792N CST3240",
    .mask = INPUT_EVENT_MASK_ABS | INPUT_EVENT_MASK_BTN | INPUT_EVENT_MASK_MTT,
    .event = cst_input_event,
    .sync = cst_input_sync,
};

static bool cst_script_int(QDict *row, const char *name, int64_t *value)
{
    QNum *number = qobject_to(QNum, qdict_get(row, name));

    return number && qnum_get_try_int(number, value);
}

static TouchOp cst_script_op(const char *op)
{
    static const char *const names[] = { "press", "move", "release", "wait" };

    for (unsigned i = 0; i < ARRAY_SIZE(names); i++) {
        if (!g_strcmp0(names[i], op)) {
            return i;
        }
    }
    return TOUCH_INVALID;
}

static bool cst_load_script(WL83CST3240 *s, const char *path, Error **errp)
{
    g_autoptr(GError) file_error = NULL;
    g_autofree char *data = NULL;
    QObject *root = NULL;
    QList *list;
    const QListEntry *entry;

    if (!g_file_get_contents(path, &data, NULL, &file_error)) {
        error_setg(errp, "touch-script: %s", file_error->message);
        return false;
    }
    root = qobject_from_json(data, errp);
    if (!root) {
        error_prepend(errp, "touch-script: ");
        return false;
    }
    list = qobject_to(QList, root);
    if (!list) {
        error_setg(errp, "touch-script: expected a JSON array");
        qobject_unref(root);
        return false;
    }
    s->script = g_array_new(false, false, sizeof(TouchEvent));
    QLIST_FOREACH_ENTRY(list, entry) {
        QDict *row = qobject_to(QDict, qlist_entry_obj(entry));
        int64_t delay = 0, x = 0, y = 0;
        const char *op = row ? qdict_get_try_str(row, "op") : NULL;
        TouchOp kind = cst_script_op(op);
        bool has_point = kind == TOUCH_PRESS || kind == TOUCH_MOVE;

        if (kind == TOUCH_INVALID ||
            (qdict_haskey(row, "after_ms") &&
             (!cst_script_int(row, "after_ms", &delay) ||
              delay < 0 || delay > UINT32_MAX)) ||
            (has_point && (!cst_script_int(row, "x", &x) || x < 0 ||
                           x >= s->width || !cst_script_int(row, "y", &y) ||
                           y < 0 || y >= s->height))) {
            error_setg(errp, "touch-script: invalid event at index %u",
                       s->script->len);
            qobject_unref(root);
            return false;
        }
        TouchEvent event = { .op = kind, .x = x, .y = y, .after_ms = delay };
        g_array_append_val(s->script, event);
    }
    qobject_unref(root);
    return true;
}

static void cst_schedule_script(WL83CST3240 *s)
{
    if (s->script && s->script_index < s->script->len) {
        TouchEvent *event = &g_array_index(s->script, TouchEvent, s->script_index);

        timer_mod(s->script_timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) +
                                  event->after_ms);
    }
}

static void cst_run_script(void *opaque)
{
    WL83CST3240 *s = opaque;
    TouchEvent *event = &g_array_index(s->script, TouchEvent, s->script_index++);

    cst_submit(s, event->op, event->x, event->y);
    cst_schedule_script(s);
}

static void cst_scanout_ready(void *opaque, int n, int level)
{
    WL83CST3240 *s = opaque;

    if (level && !s->ready) {
        s->ready = true;
        cst_next_sample(s);
        cst_schedule_script(s);
    }
}

static void cst_reset(DeviceState *dev)
{
    WL83CST3240 *s = WL83_CST3240(dev);

    timer_del(s->script_timer);
    s->script_index = 0;
    g_queue_clear_full(&s->samples, g_free);
    s->current = (TouchSample) { 0 };
    s->active = s->stop_ready = false;
    s->ready = s->normal = s->info_mode = false;
    s->down = s->input_down = s->input_changed = false;
    s->touch_slot = -1;
    s->x = s->y = s->input_x = s->input_y = 0;
    s->command = 0;
    s->write_count = s->read_count = 0;
    qemu_irq_raise(s->pa03);
}

static void cst_unrealize(DeviceState *dev)
{
    WL83CST3240 *s = WL83_CST3240(dev);

    cst_reset(dev);
    timer_free(s->script_timer);
    g_clear_pointer(&s->script, g_array_unref);
    qemu_input_handler_unregister(s->handler);
}

static void cst_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);

    dc->desc = "AC792N CST3240 touch preview";
    dc->user_creatable = false;
    dc->unrealize = cst_unrealize;
    device_class_set_legacy_reset(dc, cst_reset);
    sc->event = cst_event;
    sc->send = cst_send;
    sc->recv = cst_recv;
}

static const TypeInfo cst_type = {
    .name = TYPE_WL83_CST3240,
    .parent = TYPE_I2C_SLAVE,
    .instance_size = sizeof(WL83CST3240),
    .class_init = cst_class_init,
};

static void cst_register_types(void)
{
    type_register_static(&cst_type);
}
type_init(cst_register_types)

qemu_irq wl83_cst3240_init(DeviceState *iic, qemu_irq pa03, unsigned width,
                          unsigned height, bool swap_xy, bool x_mirror,
                          bool y_mirror, const char *script)
{
    BusState *bus = qdev_get_child_bus(iic, "wl83-iic0");
    I2CSlave *slave = i2c_slave_new(TYPE_WL83_CST3240, 0x5a);
    DeviceState *dev = DEVICE(slave);
    WL83CST3240 *s = WL83_CST3240(dev);

    s->pa03 = pa03;
    s->width = width;
    s->height = height;
    s->swap_xy = swap_xy;
    s->x_mirror = x_mirror;
    s->y_mirror = y_mirror;

    if (script && !cst_load_script(s, script, &error_fatal)) {
        g_assert_not_reached();
    }
    s->script_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, cst_run_script, s);
    s->handler = qemu_input_handler_register(dev, &cst_handler);
    cst_reset(dev);
    i2c_slave_realize_and_unref(slave, I2C_BUS(bus), &error_fatal);
    return qemu_allocate_irq(cst_scanout_ready, s, 0);
}
