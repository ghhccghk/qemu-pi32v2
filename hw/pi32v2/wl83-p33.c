/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-p33.h"

enum {
    P33_BASE = 0x00fc0100,
    P33_PMU_CONTROL = 0,
    P33_CON = 4,
    P33_DAT = 8,
    P33_CS = BIT(0),
    P33_START = BIT(2),
    P33_ALT_BANK = BIT(8),
    P33_OR = 0x20,
    P33_AND = 0x40,
    P33_READ = 0x80,
    P33_ANA_FLOW0 = 0x00,
    P33_PMU_ADC0 = 0x04,
    P33_IOV_CON0 = 0x06,
    P33_DCV_CON0 = 0x08,
    P33_DCD_CON0 = 0x09,
    P33_DCD_CON1 = 0x0a,
    P33_DVD_CON0 = 0x0b,
    P33_VLVD_CON = 0x10,
    P33_RTC_WAKE_ACK = BIT(6),
    P33_RST_SRC = 0x12,
    P33_LRC_CON0 = 0x13,
    P33_LRC_CON1 = 0x14,
    P33_RST_CON0 = 0x15,
    P33_VLD_KEEP = 0x17,
    P33_WDT_CON = 0x18,
    P33_AVD18_CON0 = 0x1a,
    P33_AVD28_CON0 = 0x1b,
    P33_PMU_CON0 = 0x30,
    P33_PMU_CON4 = 0x34,
    P33_LP_PRP0 = 0x36,
    P33_LP_PRP1 = 0x37,
    P33_RST_FLAG = 0x3c,
    P33_LP_TMR0_CON = 0x58,
    P33_WVDD_AUTO0 = 0x6c,
    P33_WVDD_AUTO1 = 0x6d,
    P33_PINR_CON = 0x90,
    P33_PINR_SAFE = 0x91,
    P33_PCNT_CON = 0x92,
    P33_PR_PWR = 0xa0,
    P33_PR_PWR_MCLR = BIT(3),
    P33_RTC_ADC0 = 0xa3,
    P33_CLK_CON0 = 0xa6,
    P33_WKUP_SRC = 0xa8,
    P33_WKUP_RTC = BIT(4),
    P33_EFUSE_CON0 = 0xb0,
    P33_EFUSE_CON1 = 0xb1,
    P33_EFUSE_CON2 = 0xb2,
    P33_EFUSE_RDAT = 0xb3,
    P33_PORT_SEL0 = 0xc0,
    P33_PORT_SEL11 = 0xcb,
    P33_WKUP_FLT_EN0 = 0xe0,
    P33_WKUP_P_IE0 = 0xe1,
    P33_WKUP_N_IE0 = 0xe2,
    P33_WKUP_P_CPND0 = 0xe4,
    P33_WKUP_N_CPND0 = 0xe5,
    P33_WKUP_P_PND0 = 0xe6,
    P33_WKUP_N_PND0 = 0xe7,
    P33_WKUP_FLT_EN1 = 0xe8,
    P33_WKUP_P_IE1 = 0xe9,
    P33_WKUP_N_IE1 = 0xea,
    P33_WKUP_P_CPND1 = 0xec,
    P33_WKUP_N_CPND1 = 0xed,
    P33_WKUP_P_PND1 = 0xee,
    P33_WKUP_N_PND1 = 0xef,
    P33_PV_DIR = 0xf1,
    P33_PV_HD = 0xf5,
    RTC_ALM_CON = 0x80,
    RTC_ALM_CONFIG_MASK = 0x1d,
    RTC_ALM_ENABLE = BIT(0),
    RTC_ALM_PENDING = BIT(7),
    RTC_CON0 = 0x84,
    RTC_WRITE_TIME = 0x01,
    RTC_WRITE_ALARM = 0x02,
    RTC_READ_TIME = 0x10,
    RTC_READ_ALARM = 0x20,
    RTC_PAYLOAD_SIZE = 6,
    RTC_WKUP_P_IE0 = 0x91,
    RTC_WKUP_N_IE0 = 0x92,
    RTC_WKUP_P_PND0 = 0x95,
    RTC_WKUP_N_PND0 = 0x96,
    RTC_PR_DIR = 0x9b,
    RTC_PR_HD = 0x9f,
    RTC_TIME_CON = 0xa0,
    RTC_TIME_PND = 0xa2,
    RTC_ADC_CON = 0xa4,
    RTC_ADC_DETECT_EN = BIT(0),
    RTC_ADC_CHANNEL_MASK = 3 << 1,
    RTC_OSL_CON = 0xa5,
    RTC_WKUP_SRC = 0xa8,
    RTC_WKUP_ALARM = BIT(0),
    RTC_RST_CON = 0xab,
};

struct WL83P33 {
    MemoryRegion iomem;
    uint32_t con;
    uint32_t pmu_control;
    uint8_t dat, command, address, count;
    uint8_t vld_keep, wdt_con;
    uint8_t pinr_con, pinr_safe;
    uint8_t pr_pwr;
    uint8_t rst_con0;
    uint8_t rst_src, rst_flag, rtc_rst_con;
    uint8_t ana_flow0, pmu_adc0, dcd_con0, dcd_con1;
    uint8_t iov_con0, dcv_con0, dvd_con0;
    uint8_t avd18_con0, avd28_con0;
    uint8_t wvdd_auto[2], rtc_adc_con, rtc_osl_con;
    uint8_t rtc_adc0;
    bool rtc_adc_fixture;
    bool rtc_calendar_enabled;
    uint8_t rtc_alm_con, rtc_time_con;
    uint8_t rtc_calendar_op, rtc_payload[RTC_PAYLOAD_SIZE];
    uint64_t rtc_initial[2], rtc_time, rtc_alarm;
    int64_t rtc_time_ns;
    QEMUTimer *rtc_alarm_timer;
    CPUState *rtc_irq_cpu;
    bool rtc_alarm_pending, rtc_wake_pending;
    uint8_t lrc_con[2], pmu_con0, pmu_con4, lp_prp[2], lp_tmr0_con, clk_con0;
    uint8_t vlvd_con, pcnt_con;
    uint8_t efuse_con[3];
    uint32_t efuse_pages[2];
    bool efuse_configured;
    uint8_t wkup_ie[2][2], wkup_pending[2][2];
    uint8_t port_sel[P33_PORT_SEL11 - P33_PORT_SEL0 + 1];
    uint8_t wkup_flt_en[2];
    uint8_t pv[P33_PV_HD - P33_PV_DIR + 1];
    uint8_t rtc_wkup_ie[2];
    uint8_t rtc_pr[RTC_PR_HD - RTC_PR_DIR + 1];
    WL83MCLRState initial_mclr;
};

uint8_t wl83_p33_adc_mux(const WL83P33 *s)
{
    return s->pmu_adc0;
}

bool wl83_p33_rtc_adc_input(const WL83P33 *s, bool *pd)
{
    /* The SDK uses RTC detector channel 3 for its access check. */
    if (!s->rtc_adc_fixture ||
        (s->rtc_adc_con & (RTC_ADC_DETECT_EN | RTC_ADC_CHANNEL_MASK)) !=
        (RTC_ADC_DETECT_EN | (3 << 1))) {
        return false;
    }
    *pd = s->rtc_adc0 & BIT(0);
    return true;
}

static uint8_t *wl83_p33_register(WL83P33 *s, bool rtc)
{
    if (rtc) {
        switch (s->address) {
        case RTC_WKUP_P_IE0 ... RTC_WKUP_N_IE0:
            return &s->rtc_wkup_ie[s->address - RTC_WKUP_P_IE0];
        case RTC_PR_DIR ... RTC_PR_HD:
            return &s->rtc_pr[s->address - RTC_PR_DIR];
        case RTC_ALM_CON:
            return s->rtc_calendar_enabled ? &s->rtc_alm_con : NULL;
        case RTC_TIME_CON:
            return s->rtc_calendar_enabled ? &s->rtc_time_con : NULL;
        case RTC_ADC_CON:
            return &s->rtc_adc_con;
        case RTC_OSL_CON:
            return &s->rtc_osl_con;
        case RTC_RST_CON:
            return &s->rtc_rst_con;
        default:
            return NULL;
        }
    }

    switch (s->address) {
    case P33_ANA_FLOW0:
        return &s->ana_flow0;
    case P33_PMU_ADC0:
        return &s->pmu_adc0;
    case P33_IOV_CON0:
        return &s->iov_con0;
    case P33_DCV_CON0:
        return &s->dcv_con0;
    case P33_DCD_CON0:
        return &s->dcd_con0;
    case P33_DCD_CON1:
        return &s->dcd_con1;
    case P33_DVD_CON0:
        return &s->dvd_con0;
    case P33_VLVD_CON:
        return &s->vlvd_con;
    case P33_RST_SRC:
        return &s->rst_src;
    case P33_LRC_CON0 ... P33_LRC_CON1:
        return &s->lrc_con[s->address - P33_LRC_CON0];
    case P33_RST_CON0:
        return &s->rst_con0;
    case P33_VLD_KEEP:
        return &s->vld_keep;
    case P33_WDT_CON:
        return &s->wdt_con;
    case P33_AVD18_CON0:
        return &s->avd18_con0;
    case P33_AVD28_CON0:
        return &s->avd28_con0;
    case P33_PMU_CON0:
        return &s->pmu_con0;
    case P33_PMU_CON4:
        return &s->pmu_con4;
    case P33_LP_PRP0 ... P33_LP_PRP1:
        return &s->lp_prp[s->address - P33_LP_PRP0];
    case P33_RST_FLAG:
        return &s->rst_flag;
    case P33_LP_TMR0_CON:
        return &s->lp_tmr0_con;
    case P33_WVDD_AUTO0 ... P33_WVDD_AUTO1:
        return &s->wvdd_auto[s->address - P33_WVDD_AUTO0];
    case P33_PINR_CON:
        return &s->pinr_con;
    case P33_PINR_SAFE:
        return &s->pinr_safe;
    case P33_PCNT_CON:
        return &s->pcnt_con;
    case P33_PR_PWR:
        if (s->initial_mclr == WL83_MCLR_UNSET) {
            qemu_log_mask(LOG_UNIMP,
                          "wl83-p33: configure MCLR with -M wl83-elf,mclr=on|off\n");
            return NULL;
        }
        return &s->pr_pwr;
    case P33_RTC_ADC0:
        return s->rtc_adc_fixture ? &s->rtc_adc0 : NULL;
    case P33_CLK_CON0:
        return &s->clk_con0;
    case P33_EFUSE_CON0 ... P33_EFUSE_CON2:
        return &s->efuse_con[s->address - P33_EFUSE_CON0];
    case P33_PORT_SEL0 ... P33_PORT_SEL11:
        return &s->port_sel[s->address - P33_PORT_SEL0];
    case P33_WKUP_FLT_EN0:
        return &s->wkup_flt_en[0];
    case P33_WKUP_FLT_EN1:
        return &s->wkup_flt_en[1];
    case P33_WKUP_P_IE0 ... P33_WKUP_N_IE0:
        return &s->wkup_ie[0][s->address - P33_WKUP_P_IE0];
    case P33_WKUP_P_IE1 ... P33_WKUP_N_IE1:
        return &s->wkup_ie[1][s->address - P33_WKUP_P_IE1];
    case P33_WKUP_P_PND0 ... P33_WKUP_N_PND0:
        return &s->wkup_pending[0][s->address - P33_WKUP_P_PND0];
    case P33_WKUP_P_PND1 ... P33_WKUP_N_PND1:
        return &s->wkup_pending[1][s->address - P33_WKUP_P_PND1];
    case P33_PV_DIR ... P33_PV_HD:
        return &s->pv[s->address - P33_PV_DIR];
    default:
        return NULL;
    }
}

static void wl83_p33_rtc_schedule_alarm(WL83P33 *s)
{
    uint64_t seconds;
    int64_t now, elapsed, delay, remaining;

    timer_del(s->rtc_alarm_timer);
    if (!(s->rtc_alm_con & RTC_ALM_ENABLE) || s->rtc_alarm_pending) {
        return;
    }
    now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    elapsed = now - s->rtc_time_ns;
    seconds = (s->rtc_time + elapsed / NANOSECONDS_PER_SECOND) %
              WL83_RTC_CALENDAR_SECONDS;
    if (s->rtc_alarm <= seconds) {
        return;
    }
    delay = (s->rtc_alarm - seconds) * NANOSECONDS_PER_SECOND;
    remaining = delay - elapsed % NANOSECONDS_PER_SECOND;
    timer_mod_ns(s->rtc_alarm_timer, MIN(now, INT64_MAX - remaining) + remaining);
}

static void wl83_p33_rtc_alarm_expired(void *opaque)
{
    WL83P33 *s = opaque;

    s->rtc_alarm_pending = true;
    s->rtc_wake_pending = true;
    wl83_core_set_pmu_soft_irq(s->rtc_irq_cpu, true);
}

static bool wl83_p33_rtc_calendar_byte(WL83P33 *s)
{
    unsigned index;
    uint64_t seconds;
    uint8_t *data = s->rtc_payload;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->rtc_calendar_enabled) {
        return false;
    }
    if (s->count == 2) {
        if (s->command == P33_OR &&
            (s->dat == RTC_READ_TIME || s->dat == RTC_READ_ALARM)) {
            /* Read the entire timestamp from one snapshot. */
            seconds = s->dat == RTC_READ_ALARM ? s->rtc_alarm :
                s->rtc_time + (now - s->rtc_time_ns) / NANOSECONDS_PER_SECOND;
            data[0] = 0;
            stw_be_p(data + 1, (seconds % WL83_RTC_CALENDAR_SECONDS) / 86400);
            data[3] = seconds / 3600 % 24;
            data[4] = seconds / 60 % 60;
            data[5] = seconds % 60;
        } else if (s->command != 0 ||
                   (s->dat != RTC_WRITE_TIME && s->dat != RTC_WRITE_ALARM)) {
            return false;
        }
        s->rtc_calendar_op = s->dat;
        return true;
    }

    index = s->count - 3;
    if (index >= RTC_PAYLOAD_SIZE) {
        return false;
    }
    if (s->rtc_calendar_op == RTC_READ_TIME ||
        s->rtc_calendar_op == RTC_READ_ALARM) {
        s->dat = data[index];
        return true;
    }

    data[index] = s->dat;
    if (index != RTC_PAYLOAD_SIZE - 1) {
        return true;
    }
    if (data[0] || data[3] >= 24 || data[4] >= 60 || data[5] >= 60) {
        return false;
    }
    seconds = ((uint64_t)lduw_be_p(data + 1) * 24 + data[3]) * 3600 +
              data[4] * 60 + data[5];
    if (s->rtc_calendar_op == RTC_WRITE_TIME) {
        s->rtc_time = seconds;
        s->rtc_time_ns = now;
    } else {
        s->rtc_alarm = seconds;
    }
    wl83_p33_rtc_schedule_alarm(s);
    return true;
}

static bool wl83_p33_transfer(WL83P33 *s, bool rtc)
{
    uint8_t *reg;
    uint8_t mask = UINT8_MAX;
    uint8_t value;

    if (rtc && s->count >= 2 && s->address == RTC_CON0) {
        if (!wl83_p33_rtc_calendar_byte(s)) {
            return false;
        }
        s->count++;
        return true;
    }

    switch (s->count) {
    case 0:
        if (s->dat != 0 && s->dat != P33_READ && s->dat != P33_OR &&
            s->dat != P33_AND) {
            return false;
        }
        s->command = s->dat;
        break;
    case 1:
        s->address = s->dat;
        break;
    case 2:
        if (s->rtc_calendar_enabled && s->command == P33_READ) {
            if (!rtc && s->address == P33_WKUP_SRC) {
                s->dat = s->rtc_wake_pending ? P33_WKUP_RTC : 0;
                break;
            }
            if (rtc && s->address == RTC_WKUP_SRC) {
                s->dat = s->rtc_alarm_pending ? RTC_WKUP_ALARM : 0;
                break;
            }
            if (rtc && (s->address == RTC_TIME_PND ||
                        s->address == RTC_WKUP_P_PND0 ||
                        s->address == RTC_WKUP_N_PND0)) {
                /* The calendar supplies an alarm source only. */
                s->dat = 0;
                break;
            }
        }
        if (!rtc && s->address == P33_EFUSE_RDAT) {
            unsigned page = s->efuse_con[0] >> 6;
            unsigned byte = extract32(s->efuse_con[1], 2, 2);

            if (!s->efuse_configured) {
                qemu_log_mask(LOG_UNIMP,
                              "wl83-p33: set efuse-pages=PAGE0:PAGE1\n");
                return false;
            }
            if (s->command != P33_READ || page >= ARRAY_SIZE(s->efuse_pages) ||
                (s->efuse_con[1] & ~0x0c) != 0x82 ||
                (s->efuse_con[2] & 0x30)) {
                return false;
            }
            s->dat = s->efuse_pages[page] >> (byte * 8);
            break;
        }
        if (!rtc && (s->address == P33_WKUP_P_CPND0 ||
                     s->address == P33_WKUP_N_CPND0 ||
                     s->address == P33_WKUP_P_CPND1 ||
                     s->address == P33_WKUP_N_CPND1)) {
            /* Both banks place the pending register two bytes after clear. */
            unsigned bank = s->address >= P33_WKUP_P_CPND1;
            unsigned edge = s->address & 1;

            if (s->command == P33_READ) {
                s->dat = 0;
            } else if (s->command != P33_AND) {
                s->wkup_pending[bank][edge] &= ~s->dat;
            }
            break;
        }
        reg = wl83_p33_register(s, rtc);
        if (!reg) {
            return false;
        }
        if (rtc && s->address == RTC_ALM_CON) {
            mask = RTC_ALM_CONFIG_MASK;
        } else if (rtc && s->address == RTC_TIME_CON) {
            mask = 0x0f;
        }
        if (s->command == P33_READ) {
            s->dat = *reg;
            if (rtc && s->address == RTC_ALM_CON && s->rtc_alarm_pending) {
                s->dat |= RTC_ALM_PENDING;
            }
        } else {
            value = s->command == P33_OR ? *reg | s->dat :
                    s->command == P33_AND ? *reg & s->dat : s->dat;
            if (value & ~mask) {
                return false;
            }
            *reg = value;
            if (rtc && s->address == RTC_ALM_CON) {
                if (!(value & RTC_ALM_ENABLE)) {
                    s->rtc_alarm_pending = false;
                }
                wl83_p33_rtc_schedule_alarm(s);
            }
            if (!rtc && s->address == P33_VLVD_CON &&
                s->rtc_calendar_enabled && s->command != P33_AND &&
                (s->dat & P33_RTC_WAKE_ACK)) {
                s->rtc_wake_pending = false;
                s->vlvd_con &= ~P33_RTC_WAKE_ACK;
                wl83_core_set_pmu_soft_irq(s->rtc_irq_cpu, false);
            }
        }
        break;
    default:
        return false;
    }
    s->count++;
    return true;
}

static MemTxResult wl83_p33_read(void *opaque, hwaddr addr, uint64_t *value,
                                 unsigned size, MemTxAttrs attrs)
{
    WL83P33 *s = opaque;

    *value = addr == P33_PMU_CONTROL ? s->pmu_control :
             addr == P33_CON ? s->con : s->dat;
    return MEMTX_OK;
}

static MemTxResult wl83_p33_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83P33 *s = opaque;

    if (addr == P33_PMU_CONTROL) {
        s->pmu_control = value;
        return MEMTX_OK;
    }
    if (addr == P33_DAT) {
        s->dat = value;
        return MEMTX_OK;
    }
    if ((value & ~(uint64_t)(P33_CS | P33_START | P33_ALT_BANK)) ||
        ((value & s->con & P33_CS) && ((value ^ s->con) & P33_ALT_BANK))) {
        qemu_log_mask(LOG_UNIMP, "wl83-p33: unsupported SPI_CON write %#"
                      PRIx64 "\n", value);
        return MEMTX_ERROR;
    }
    if ((value & P33_START) &&
        (!(value & s->con & P33_CS) ||
         !wl83_p33_transfer(s, value & P33_ALT_BANK))) {
        qemu_log_mask(LOG_UNIMP, "wl83-p33: unsupported transfer byte %#x"
                      " (command %#x, address %#x, count %u)\n",
                      s->dat, s->command, s->address, s->count);
        return MEMTX_ERROR;
    }
    if (!(value & P33_CS)) {
        s->count = 0;
    }
    /* Complete each byte synchronously, with BUSY reading clear. */
    s->con = value & ~P33_START;
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_p33_ops = {
    .read_with_attrs = wl83_p33_read,
    .write_with_attrs = wl83_p33_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_p33_reset(void *opaque)
{
    WL83P33 *s = opaque;

    s->con = 0;
    s->pmu_control = 0;
    s->dat = 0;
    s->command = 0;
    s->address = 0;
    s->count = 0;
    s->vld_keep = 0;
    s->wdt_con = 0;
    s->pinr_con = 0;
    s->pinr_safe = 0;
    s->rst_con0 = 0;
    s->rst_src = 0;
    s->rst_flag = 0;
    s->rtc_rst_con = 0;
    s->rtc_time_con = 0;
    s->rtc_alm_con = 0;
    s->rtc_calendar_op = 0;
    s->rtc_time = s->rtc_initial[0];
    s->rtc_alarm = s->rtc_initial[1];
    s->rtc_time_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->rtc_alarm_pending = false;
    s->rtc_wake_pending = false;
    if (s->rtc_alarm_timer) {
        timer_del(s->rtc_alarm_timer);
        wl83_core_set_pmu_soft_irq(s->rtc_irq_cpu, false);
    }
    s->ana_flow0 = 0;
    s->pmu_adc0 = 0;
    s->iov_con0 = 0;
    s->dcv_con0 = 0;
    s->dvd_con0 = 0;
    s->avd18_con0 = 0;
    s->avd28_con0 = 0;
    memset(s->wvdd_auto, 0, sizeof(s->wvdd_auto));
    s->rtc_adc0 = 0;
    s->rtc_adc_con = 0;
    s->rtc_osl_con = 0;
    s->dcd_con0 = 0;
    s->dcd_con1 = 0;
    memset(s->lrc_con, 0, sizeof(s->lrc_con));
    s->pmu_con0 = 0;
    s->pmu_con4 = 0;
    memset(s->lp_prp, 0, sizeof(s->lp_prp));
    s->lp_tmr0_con = 0;
    s->clk_con0 = 0;
    s->vlvd_con = 0;
    s->pcnt_con = 0;
    memset(s->efuse_con, 0, sizeof(s->efuse_con));
    memset(s->wkup_ie, 0, sizeof(s->wkup_ie));
    memset(s->port_sel, 0, sizeof(s->port_sel));
    memset(s->wkup_flt_en, 0, sizeof(s->wkup_flt_en));
    memset(s->wkup_pending, 0, sizeof(s->wkup_pending));
    memset(s->pv, 0, sizeof(s->pv));
    memset(s->rtc_wkup_ie, 0, sizeof(s->rtc_wkup_ie));
    memset(s->rtc_pr, 0, sizeof(s->rtc_pr));
    s->pr_pwr = s->initial_mclr == WL83_MCLR_ON ? P33_PR_PWR_MCLR : 0;
}

WL83P33 *wl83_p33_init(WL83MCLRState mclr, const uint32_t *efuse_pages,
                       bool rtc_adc_fixture, const uint64_t *rtc_calendar,
                       CPUState *cpu)
{
    WL83P33 *s = g_new0(WL83P33, 1);

    s->initial_mclr = mclr;
    s->rtc_adc_fixture = rtc_adc_fixture;
    if (rtc_calendar) {
        memcpy(s->rtc_initial, rtc_calendar, sizeof(s->rtc_initial));
        s->rtc_calendar_enabled = true;
        s->rtc_irq_cpu = cpu;
        s->rtc_alarm_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                          wl83_p33_rtc_alarm_expired, s);
    }
    if (efuse_pages) {
        memcpy(s->efuse_pages, efuse_pages, sizeof(s->efuse_pages));
        s->efuse_configured = true;
    }
    memory_region_init_io(&s->iomem, NULL, &wl83_p33_ops, s, "wl83-p33", 12);
    memory_region_add_subregion(get_system_memory(), P33_BASE, &s->iomem);
    qemu_register_reset(wl83_p33_reset, s);
    return s;
}
