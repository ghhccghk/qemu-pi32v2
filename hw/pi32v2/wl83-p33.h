/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HW_PI32V2_WL83_P33_H
#define HW_PI32V2_WL83_P33_H

typedef enum WL83MCLRState {
    WL83_MCLR_UNSET,
    WL83_MCLR_OFF,
    WL83_MCLR_ON,
} WL83MCLRState;

typedef struct WL83P33 WL83P33;

/* The RTC calendar encodes the day since 2000 in two bytes. */
#define WL83_RTC_CALENDAR_SECONDS (UINT64_C(65536) * 86400)

WL83P33 *wl83_p33_init(WL83MCLRState mclr, const uint32_t *efuse_pages,
                       bool rtc_adc_fixture, const uint64_t *rtc_calendar,
                       CPUState *cpu);
uint8_t wl83_p33_adc_mux(const WL83P33 *s);
bool wl83_p33_rtc_adc_input(const WL83P33 *s, bool *pd);

#endif
