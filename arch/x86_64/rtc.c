#include "ncos.h"
#include "io.h"

#define CMOS_ADDR 0x70U
#define CMOS_DATA 0x71U

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_ADDR, reg);
    return inb(CMOS_DATA);
}

static bool rtc_updating(void) {
    return (cmos_read(0x0AU) & 0x80U) != 0U;
}

static uint8_t bcd_to_bin(uint8_t v) {
    return (uint8_t)(((v >> 4) * 10U) + (v & 0x0FU));
}

void rtc_read(rtc_time_t *out) {
    uint8_t sec;
    uint8_t min;
    uint8_t hour;
    uint8_t day;
    uint8_t mon;
    uint8_t year;
    uint8_t reg_b;
    uint32_t guard = 0U;

    if (!out) {
        return;
    }

    while (rtc_updating() && guard < 100000U) {
        guard++;
    }

    sec   = cmos_read(0x00U);
    min   = cmos_read(0x02U);
    hour  = cmos_read(0x04U);
    day   = cmos_read(0x07U);
    mon   = cmos_read(0x08U);
    year  = cmos_read(0x09U);
    reg_b = cmos_read(0x0BU);

    if ((reg_b & 0x04U) == 0U) {
        sec  = bcd_to_bin(sec);
        min  = bcd_to_bin(min);
        hour = (uint8_t)(bcd_to_bin((uint8_t)(hour & 0x7FU)) | (hour & 0x80U));
        day  = bcd_to_bin(day);
        mon  = bcd_to_bin(mon);
        year = bcd_to_bin(year);
    }

    if ((reg_b & 0x02U) == 0U && (hour & 0x80U) != 0U) {
        hour = (uint8_t)(((hour & 0x7FU) + 12U) % 24U);
    }

    out->year   = (uint16_t)(2000U + year);
    out->month  = mon;
    out->day    = day;
    out->hour   = hour;
    out->minute = min;
    out->second = sec;
}
