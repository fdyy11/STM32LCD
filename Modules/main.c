/**
 * Off-grid energy monitor UI for a 320x240 ST7789 LCD.
 */

#include "stm32f10x.h"
#include "lcd_st7789.h"
#include "battery_rs485.h"
#include "inverter_modbus.h"
#include "battery_pages.h"
#include "wifi_uart4.h"
#include "startup_logo.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define UI_PAGE_OVERVIEW  0u
#define UI_PAGE_INVERTER  1u
#define UI_PAGE_PV        2u
#define UI_PAGE_BATTERY   3u
#define UI_PAGE_BATTERY_DETAIL 4u
#define UI_PAGE_SENSOR    5u
#define UI_PAGE_COUNT     6u
#define COLOR_DARK_GRAY   0x4208u

typedef struct {
    int16_t temperature_tenth_c;
    uint16_t humidity_tenth_percent;
    uint16_t wind_tenth_mps;
    uint8_t rain_detected;
} ExternalSensorData;

typedef struct {
    uint32_t available_mask;
    uint8_t address_valid;
    uint16_t system_voltage_mv;
    int32_t system_current_ma;
    uint8_t system_soc_percent;
    uint8_t average_soh_percent;
    int32_t average_cell_temperature_centi_c;
    int32_t charge_current_ma;
    int32_t discharge_current_ma;
    uint8_t alarm_status_1;
    uint8_t alarm_status_2;
    uint8_t protection_status_1;
    uint8_t protection_status_2;
    uint8_t charge_status;
    BatteryError last_error;
} BatteryUiSnapshot;

static ExternalSensorData external_sensors = {
    285,
    452,
    32,
    0
};

static void delay_ms(volatile uint32_t ms)
{
    while(ms--) {
        for(volatile uint32_t i = 0u; i < 500u; i++) {
            __asm__("nop");
        }
    }
}

static void delay_key_debounce(void)
{
    delay_ms(1u);
}

static void draw_border(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color)
{
    LCD_Fill(x1, y1, x2, y1 + 1u, color);
    LCD_Fill(x1, y2 - 1u, x2, y2, color);
    LCD_Fill(x1, y1, x1 + 1u, y2, color);
    LCD_Fill(x2 - 1u, y1, x2, y2, color);
}

static void draw_arrow(uint16_t x, uint16_t y, uint16_t length,
                       uint8_t right, uint16_t color)
{
    uint16_t tip = right ? x + length : x;
    LCD_Fill(x, y, x + length, y + 1u, color);
    for(uint16_t i = 1u; i <= 4u; i++) {
        uint16_t arrow_x = right ? tip - i : tip + i;
        LCD_Fill(arrow_x, y - i, arrow_x, y + 1u + i, color);
    }
}

static void draw_flow_arrow(uint16_t x, uint16_t y, uint16_t length,
                            uint8_t right, uint8_t active, uint8_t phase,
                            uint16_t color)
{
    draw_arrow(x, y, length, right, COLOR_DARK_GRAY);
    if(active) {
        uint16_t progress = (uint16_t)(((uint32_t)(length + 1u) * (phase + 1u)) / 8u);
        if(right) {
            LCD_Fill(x, y, x + progress - 1u, y + 1u, color);
        } else {
            LCD_Fill(x + length + 1u - progress, y, x + length, y + 1u, color);
        }
        if(phase == 7u) {
            uint16_t tip = right ? x + length : x;
            for(uint16_t i = 1u; i <= 4u; i++) {
                uint16_t arrow_x = right ? tip - i : tip + i;
                LCD_Fill(arrow_x, y - i, arrow_x, y + 1u + i, color);
            }
        }
    }
}

static void format_value(char *buffer, uint16_t size, int32_t value_tenths, const char *unit)
{
    char sign = (value_tenths < 0) ? '-' : ' ';
    uint32_t value = (value_tenths < 0) ? (uint32_t)(-value_tenths) : (uint32_t)value_tenths;

    (void)snprintf(buffer, size, "%c%u.%u%s",
                   sign, (unsigned int)(value / 10u),
                   (unsigned int)(value % 10u), unit);
}

static uint8_t battery_data_available(void)
{
    return g_battery_data.address_valid &&
           (g_battery_data.analog.available_mask &
            ((uint32_t)1u << BATTERY_ANALOG_TOTAL_VOLTAGE));
}

static uint8_t battery_field_available(BatteryAnalogField field)
{
    return g_battery_data.address_valid &&
           (g_battery_data.analog.available_mask & ((uint32_t)1u << field)) != 0u;
}

static void display_overview_animation(uint8_t force)
{
    static uint8_t previous_phase;
    static uint8_t previous_flow;
    static uint8_t previous_soc;
    static uint8_t previous_soc_available;
    static uint8_t previous_charging;
    static uint8_t previous_demo_mode = 0xFFu;
    uint8_t phase = (uint8_t)((Battery_RS485_GetTickMs() / 200u) % 8u);
    uint8_t flow = 0u;
    uint8_t soc_available = battery_field_available(BATTERY_ANALOG_SOC);
    uint8_t soc = soc_available ? g_battery_data.analog.system_soc_percent : 0u;
    uint8_t current_available = battery_field_available(BATTERY_ANALOG_TOTAL_CURRENT);
    uint8_t charging = current_available && g_battery_data.analog.system_current_ma > 0;
    uint8_t demo_mode = !(g_inverter_modbus_data.a1_online &&
                          g_inverter_modbus_data.b1_online);

    if(g_inverter_modbus_data.a1_runtime.valid &&
       g_inverter_modbus_data.a1_fixed.valid &&
       g_inverter_modbus_data.a1_fixed.module_init_status == 1u) {
        const uint16_t route_currents[3] = {
            g_inverter_modbus_data.a1_runtime.pv1_current_raw,
            g_inverter_modbus_data.a1_runtime.pv2_current_raw,
            g_inverter_modbus_data.a1_runtime.pv3_current_raw
        };
        for(uint8_t route = 0u; route < 3u; route++) {
            if(route_currents[route] != 0u) flow |= (uint8_t)(1u << route);
        }
    }
    if(demo_mode) flow = 0u;
    if(charging) flow |= 0x08u;
    if(current_available && g_battery_data.analog.system_current_ma < 0) flow |= 0x10u;

    for(uint8_t route = 0u; route < 3u; route++) {
        uint8_t mask = (uint8_t)(1u << route);
        if(force || previous_demo_mode != demo_mode || ((flow ^ previous_flow) & mask) ||
           ((flow & mask) && phase != previous_phase)) {
            draw_flow_arrow(107u, 55u + route * 46u, 32u, 1u,
                            (flow & mask) != 0u, phase,
                            demo_mode ? COLOR_GRAY : COLOR_GREEN);
        }
    }
    if(force || previous_demo_mode != demo_mode || ((flow ^ previous_flow) & 0x08u) ||
       ((flow & 0x08u) && phase != previous_phase))
        draw_flow_arrow(208u, 63u, 35u, 1u, (flow & 0x08u) != 0u, phase,
                        demo_mode ? COLOR_GRAY : COLOR_GREEN);
    if(force || previous_demo_mode != demo_mode || ((flow ^ previous_flow) & 0x10u) ||
       ((flow & 0x10u) && phase != previous_phase))
        draw_flow_arrow(208u, 95u, 35u, 0u, (flow & 0x10u) != 0u, phase,
                        demo_mode ? COLOR_GRAY : COLOR_ORANGE);
    if(force) draw_arrow(208u, 147u, 35u, 1u, COLOR_GRAY);

    if(force || soc != previous_soc || soc_available != previous_soc_available) {
        char text[8];
        if(soc_available) {
            (void)snprintf(text, sizeof(text), "%u%%", (unsigned int)soc);
        } else {
            (void)snprintf(text, sizeof(text), "--");
        }
        LCD_Fill(235u, 6u, 259u, 21u, COLOR_BLACK);
        LCD_Show_String_With_Chinese(235u, 6u, text,
                                     soc_available ? COLOR_WHITE : COLOR_GRAY, COLOR_BLACK);
        draw_border(263u, 6u, 286u, 21u, soc_available ? COLOR_WHITE : COLOR_GRAY);
        LCD_Fill(287u, 11u, 289u, 16u, soc_available ? COLOR_WHITE : COLOR_GRAY);
    }
    if(force || soc != previous_soc || soc_available != previous_soc_available ||
       charging != previous_charging || (charging && phase != previous_phase)) {
        uint8_t level = soc > 100u ? 100u : soc;
        uint16_t fill_width = (uint16_t)((uint16_t)level * 16u / 100u);
        LCD_Fill(266u, 9u, 283u, 18u, COLOR_BLACK);
        if(soc_available && fill_width != 0u) {
            LCD_Fill(266u, 9u, (uint16_t)(265u + fill_width), 18u,
                     level <= 20u ? COLOR_RED : COLOR_GREEN);
        }
        if(charging) {
            uint16_t x = 266u + (uint16_t)phase * 2u;
            if(x <= 282u) LCD_Fill(x, 9u, x + 1u <= 282u ? x + 1u : 282u, 18u, COLOR_CYAN);
        }
    }
    previous_phase = phase;
    previous_flow = flow;
    previous_soc = soc;
    previous_soc_available = soc_available;
    previous_charging = charging;
    previous_demo_mode = demo_mode;
}

static BatteryUiSnapshot battery_ui_snapshot(void)
{
    int32_t charge_current_ma = g_battery_data.analog.system_current_ma > 0
                                    ? g_battery_data.analog.system_current_ma : 0;
    int32_t discharge_current_ma = g_battery_data.analog.system_current_ma < 0
                                       ? -g_battery_data.analog.system_current_ma : 0;
    BatteryUiSnapshot snapshot = {
        g_battery_data.analog.available_mask,
        g_battery_data.address_valid,
        g_battery_data.analog.system_voltage_mv,
        g_battery_data.analog.system_current_ma,
        g_battery_data.analog.system_soc_percent,
        g_battery_data.analog.average_soh_percent,
        g_battery_data.analog.average_cell_temperature_centi_c,
        charge_current_ma,
        discharge_current_ma,
        g_battery_data.alarms.alarm_status_1,
        g_battery_data.alarms.alarm_status_2,
        g_battery_data.alarms.protection_status_1,
        g_battery_data.alarms.protection_status_2,
        g_battery_data.charge.charge_discharge_status,
        g_battery_data.last_error
    };
    return snapshot;
}

static uint8_t battery_ui_changed(const BatteryUiSnapshot *previous)
{
    BatteryUiSnapshot current = battery_ui_snapshot();
    return previous->available_mask != current.available_mask ||
           previous->address_valid != current.address_valid ||
           previous->system_voltage_mv != current.system_voltage_mv ||
           previous->system_current_ma != current.system_current_ma ||
           previous->system_soc_percent != current.system_soc_percent ||
           previous->average_soh_percent != current.average_soh_percent ||
           previous->average_cell_temperature_centi_c != current.average_cell_temperature_centi_c ||
           previous->charge_current_ma != current.charge_current_ma ||
           previous->discharge_current_ma != current.discharge_current_ma ||
           previous->alarm_status_1 != current.alarm_status_1 ||
           previous->alarm_status_2 != current.alarm_status_2 ||
           previous->protection_status_1 != current.protection_status_1 ||
           previous->protection_status_2 != current.protection_status_2 ||
           previous->charge_status != current.charge_status ||
           previous->last_error != current.last_error;
}

static void display_battery_header(void)
{
    LCD_Show_String_With_Chinese(6u, 6u, "离网系统", COLOR_WHITE, COLOR_BLACK);
    LCD_Fill(0u, 28u, 319u, 29u, COLOR_GRAY);
}

static void display_compact_temperature(uint16_t x, uint16_t y, int32_t tenths,
                                        uint8_t max_digits)
{
    char number[24], text[28];
    const char *value;
    format_value(number, sizeof(number), tenths, "");
    value = number[0] == ' ' ? number + 1 : number;
    if(strlen(value) <= max_digits) {
        (void)snprintf(text, sizeof(text), "%s℃", value);
    } else {
        (void)snprintf(text, sizeof(text), "超限℃");
    }
    LCD_Show_String_With_Chinese(x, y, text, COLOR_CYAN, COLOR_BLACK);
}

typedef struct {
    char text[64];
    uint16_t color;
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint8_t valid;
} PvPageLine;

static PvPageLine pv_page_lines[22];
static PvPageLine inverter_page_lines[6];
static PvPageLine inverter_status_line;
static PvPageLine overview_lines[14];
static PvPageLine sensor_wifi_status_line;
static uint8_t pv_page_layout_ready;
static void cached_text_line(PvPageLine *line, uint16_t x, uint16_t y,
                             uint16_t width, const char *text, uint16_t color);

static void display_overview_battery_data(void)
{
    char text[24];
    display_overview_animation(0u);

    if(battery_data_available()) {
        uint16_t voltage_tenths = (uint16_t)(g_battery_data.analog.system_voltage_mv / 100u);
        format_value(text, sizeof(text), (int32_t)voltage_tenths, "V");
        LCD_Fill(248u, 56u, 311u, 71u, COLOR_BLACK);
        LCD_Show_String_With_Chinese(248u, 56u, text, COLOR_WHITE, COLOR_BLACK);
    } else {
        LCD_Fill(248u, 56u, 311u, 71u, COLOR_BLACK);
        LCD_Show_String_With_Chinese(248u, 56u, "--V", COLOR_GRAY, COLOR_BLACK);
    }
    if(battery_field_available(BATTERY_ANALOG_TOTAL_CURRENT)) {
        int32_t current_tenths = g_battery_data.analog.system_current_ma / 100;
        format_value(text, sizeof(text), current_tenths, "A");
        LCD_Fill(248u, 75u, 311u, 90u, COLOR_BLACK);
        LCD_Show_String_With_Chinese(248u, 75u, text,
                                     current_tenths >= 0 ? COLOR_GREEN : COLOR_ORANGE,
                                     COLOR_BLACK);
    } else {
        LCD_Fill(248u, 75u, 311u, 90u, COLOR_BLACK);
        LCD_Show_String_With_Chinese(248u, 75u, "--A", COLOR_GRAY, COLOR_BLACK);
    }
    LCD_Fill(248u, 94u, 311u, 109u, COLOR_BLACK);
    if(battery_field_available(BATTERY_ANALOG_AVERAGE_CELL_TEMPERATURE)) {
        int32_t temperature_tenths = g_battery_data.analog.average_cell_temperature_centi_c / 10;
        display_compact_temperature(248u, 94u, temperature_tenths, 6u);
    } else {
        LCD_Show_String_With_Chinese(248u, 94u, "--℃", COLOR_GRAY, COLOR_BLACK);
    }
}

static uint16_t pv_text_width(const char *text)
{
    uint16_t width = 0u;
    while(*text != '\0') {
        uint8_t ch = (uint8_t)*text;
        if(ch < 0x80u) {
            width += 8u;
            text++;
        } else if((ch & 0xF0u) == 0xE0u && text[1] != '\0' && text[2] != '\0') {
            width += 16u;
            text += 3;
        } else if((ch & 0xE0u) == 0xC0u && text[1] != '\0') {
            width += 16u;
            text += 2;
        } else {
            text++;
        }
    }
    return width;
}

static void cached_text_line(PvPageLine *line, uint16_t x, uint16_t y,
                             uint16_t width, const char *text, uint16_t color)
{
    if(!line->valid || line->color != color || strcmp(line->text, text) != 0) {
        uint16_t old_width = line->valid ? pv_text_width(line->text) : 0u;
        uint16_t new_width = pv_text_width(text);
        if(new_width > width) new_width = width;
        LCD_Show_String_With_Chinese(x, y, text, color, COLOR_BLACK);
        if(old_width > new_width) {
            uint16_t clear_x = x + new_width;
            uint16_t clear_end = x + old_width - 1u;
            if(clear_end > x + width - 1u) clear_end = x + width - 1u;
            if(clear_x <= clear_end) LCD_Fill(clear_x, y, clear_end, y + 15u, COLOR_BLACK);
        }
        (void)snprintf(line->text, sizeof(line->text), "%s", text);
        line->x = x;
        line->y = y;
        line->width = width;
        line->color = color;
        line->valid = 1u;
    }
}

static void overview_compact_value(char *text, uint16_t size, int32_t tenths,
                                   const char *unit, uint8_t max_chars)
{
    format_value(text, size, tenths, unit);
    if(text[0] == ' ') {
        size_t length = strlen(text);
        memmove(text, text + 1, length);
    }
    if(strlen(text) > max_chars) (void)snprintf(text, size, "超限");
}

static void display_overview_protocol_data(void)
{
    char text[24];
    InverterA1RuntimeData *pv = &g_inverter_modbus_data.a1_runtime;
    InverterB1Data *b1 = &g_inverter_modbus_data.b1;
    const uint16_t pv_voltages[3] = {pv->pv1_voltage_raw, pv->pv2_voltage_raw,
                                      pv->pv3_voltage_raw};
    const uint16_t pv_currents[3] = {pv->pv1_current_raw, pv->pv2_current_raw,
                                      pv->pv3_current_raw};
    uint16_t inverter_color = b1->valid ? COLOR_CYAN : COLOR_GRAY;

    for(uint8_t route = 0u; route < 3u; route++) {
        uint16_t y = 34u + route * 46u;
        uint8_t line = (uint8_t)(route * 2u);
        if(pv->valid && g_inverter_modbus_data.a1_fixed.valid &&
           g_inverter_modbus_data.a1_fixed.module_init_status == 1u) {
            overview_compact_value(text, sizeof(text), pv_voltages[route], "V", 6u);
            cached_text_line(&overview_lines[line], 8u, y + 22u, 48u, text, COLOR_CYAN);
            overview_compact_value(text, sizeof(text), pv_currents[route], "A", 6u);
            cached_text_line(&overview_lines[line + 1u], 56u, y + 22u, 48u, text, COLOR_WHITE);
        } else {
            cached_text_line(&overview_lines[line], 8u, y + 22u, 48u, "--V", COLOR_GRAY);
            cached_text_line(&overview_lines[line + 1u], 56u, y + 22u, 48u, "--A", COLOR_GRAY);
        }
    }

    if(b1->valid) {
        const int32_t values[] = {b1->ac_out_voltage_raw, b1->ac_out_freq_raw,
                                  b1->ac_out_current_raw, b1->ac_out_power_raw};
        const char *const units[] = {"V", "Hz", "A", "W"};
        for(uint8_t i = 0u; i < 4u; i++) {
            overview_compact_value(text, sizeof(text), values[i], units[i], 7u);
            cached_text_line(&overview_lines[6u + i], 144u, 60u + i * 20u,
                             56u, text, inverter_color);
        }
    } else {
        static const char *const invalid[] = {"--V", "--Hz", "--A", "--W"};
        for(uint8_t i = 0u; i < 4u; i++) {
            cached_text_line(&overview_lines[6u + i], 144u, 60u + i * 20u,
                             56u, invalid[i], COLOR_GRAY);
        }
    }
}

static void display_overview_protocol_status(void)
{
    char status[32];
    uint8_t a1_online = g_inverter_modbus_data.a1_online;
    uint8_t b1_online = g_inverter_modbus_data.b1_online;
    uint8_t battery_online = g_battery_data.successful_responses != 0u &&
                             g_battery_data.last_error == BATTERY_ERROR_NONE;

    (void)snprintf(status, sizeof(status), "MPPT通讯%s", a1_online ? "正常" : "异常");
    cached_text_line(&overview_lines[10], 8u, 196u, 144u, status,
                     a1_online ? COLOR_GREEN : COLOR_RED);
    (void)snprintf(status, sizeof(status), "逆变模块通讯%s", b1_online ? "正常" : "异常");
    cached_text_line(&overview_lines[11], 160u, 196u, 152u, status,
                     b1_online ? COLOR_GREEN : COLOR_RED);
    (void)snprintf(status, sizeof(status), "电池通讯%s", battery_online ? "正常" : "异常");
    cached_text_line(&overview_lines[12], 8u, 216u, 144u, status,
                     battery_online ? COLOR_GREEN : COLOR_RED);
    cached_text_line(&overview_lines[13], 160u, 216u, 152u,
                     WiFi_UART4_IsConnected() ? "4G模块通讯正常" : "4G模块通讯异常",
                     WiFi_UART4_IsConnected() ? COLOR_GREEN : COLOR_RED);
}

static void display_overview(void)
{
    display_battery_header();

    for(uint8_t route = 0u; route < 3u; route++) {
        uint16_t y = 34u + route * 46u;
        draw_border(4u, y, 106u, y + 42u, COLOR_WHITE);
        static const char *const route_names[] = {"PV1", "PV2", "PV3"};
        LCD_Show_String_With_Chinese(8u, y + 4u, route_names[route], COLOR_YELLOW, COLOR_BLACK);
    }

    draw_border(140u, 34u, 207u, 168u, COLOR_WHITE);
    LCD_Show_String_With_Chinese(150u, 38u, "逆变器", COLOR_YELLOW, COLOR_BLACK);
    draw_border(244u, 34u, 315u, 117u, COLOR_WHITE);
    LCD_Show_String_With_Chinese(248u, 38u, "电池", COLOR_YELLOW, COLOR_BLACK);
    display_overview_battery_data();
    draw_border(244u, 127u, 315u, 168u, COLOR_WHITE);
    LCD_Show_String_With_Chinese(248u, 131u, "负载", COLOR_YELLOW, COLOR_BLACK);
    LCD_Show_String_With_Chinese(264u, 149u, "--", COLOR_GRAY, COLOR_BLACK);

    LCD_Show_String_With_Chinese(8u, 174u, "环境", COLOR_YELLOW, COLOR_BLACK);

    display_compact_temperature(56u, 174u, external_sensors.temperature_tenth_c, 5u);

    char text[24];
    format_value(text, sizeof(text), (int32_t)external_sensors.humidity_tenth_percent, "%");
    LCD_Show_String_With_Chinese(112u, 174u, text, COLOR_WHITE, COLOR_BLACK);

    format_value(text, sizeof(text), (int32_t)external_sensors.wind_tenth_mps, "m/s");
    LCD_Show_String_With_Chinese(176u, 174u, text, COLOR_WHITE, COLOR_BLACK);

    LCD_Show_String_With_Chinese(248u, 174u,
                                 external_sensors.rain_detected ? "检测" : "干燥",
                                 external_sensors.rain_detected ? COLOR_BLUE : COLOR_GREEN,
                                 COLOR_BLACK);

    LCD_Fill(0u, 192u, 319u, 193u, COLOR_WHITE);
    LCD_Show_String_With_Chinese(292u, 6u, "1/6", COLOR_CYAN, COLOR_BLACK);
    display_overview_animation(1u);
    display_overview_protocol_data();
    display_overview_protocol_status();
}

static void pv_page_line(uint8_t index, uint16_t x, uint16_t y, uint16_t width,
                         const char *text, uint16_t color)
{
    cached_text_line(&pv_page_lines[index], x, y, width, text, color);
}

static void display_pv_page(void)
{
    char text[64], value[24];
    uint64_t total_w = 0u;
    InverterA1RuntimeData *pv = &g_inverter_modbus_data.a1_runtime;
    InverterA1FixedData *fixed = &g_inverter_modbus_data.a1_fixed;
    const uint16_t voltages[3] = {pv->pv1_voltage_raw, pv->pv2_voltage_raw,
                                   pv->pv3_voltage_raw};
    const uint16_t currents[3] = {pv->pv1_current_raw, pv->pv2_current_raw,
                                    pv->pv3_current_raw};
    const uint16_t alarms[3] = {pv->pv1_alarm, pv->pv2_alarm, pv->pv3_alarm};
    const uint32_t energies[3] = {pv->pv1_energy_raw, pv->pv2_energy_raw,
                                   pv->pv3_energy_raw};
    uint8_t values_valid = pv->valid && fixed->valid && fixed->module_init_status == 1u;
    uint8_t communication_ready = g_inverter_modbus_data.a1_online;
    uint16_t label_color = communication_ready ? COLOR_YELLOW : COLOR_GRAY;
    uint16_t value_color = communication_ready ? COLOR_CYAN : COLOR_GRAY;

    if(!pv_page_layout_ready) {
        for(uint8_t route = 0u; route < 3u; route++) {
            uint16_t y = 34u + route * 60u;
            draw_border(8u, y, 312u, y + 56u, COLOR_WHITE);
        }
        pv_page_layout_ready = 1u;
    }

    pv_page_line(0u, 8u, 8u, 184u, "三路MPPT", COLOR_YELLOW);
    pv_page_line(1u, 105u, 8u, 165u,
                 communication_ready ? "MPPT通讯正常" : "MPPT通讯异常",
                 communication_ready ? COLOR_GREEN : COLOR_RED);
    pv_page_line(2u, 278u, 8u, 32u, "3/6", COLOR_CYAN);

    for(uint8_t route = 0u; route < 3u; route++) {
        uint8_t base = (uint8_t)(3u + route * 6u);
        uint16_t y = 34u + route * 60u;
        uint64_t power_w = values_valid ? ((uint64_t)voltages[route] * currents[route]) / 100u : 0u;
        total_w += power_w;
        (void)snprintf(text, sizeof(text), "PV%u", (unsigned int)(route + 1u));
        pv_page_line(base, 12u, y + 3u, 40u, text, label_color);

        if(values_valid) {
            (void)snprintf(value, sizeof(value), "%u.%uV",
                           (unsigned int)(voltages[route] / 10u),
                           (unsigned int)(voltages[route] % 10u));
        } else {
            (void)snprintf(value, sizeof(value), "--V");
        }
        (void)snprintf(text, sizeof(text), "电压:%s", value);
        pv_page_line((uint8_t)(base + 1u), 56u, y + 3u, 104u, text, value_color);

        if(values_valid) {
            (void)snprintf(value, sizeof(value), "%u.%uA",
                           (unsigned int)(currents[route] / 10u),
                           (unsigned int)(currents[route] % 10u));
        } else {
            (void)snprintf(value, sizeof(value), "--A");
        }
        (void)snprintf(text, sizeof(text), "电流:%s", value);
        pv_page_line((uint8_t)(base + 2u), 168u, y + 3u, 135u, text,
                     communication_ready ? COLOR_WHITE : COLOR_GRAY);

        if(values_valid && power_w <= 999999u)
            (void)snprintf(text, sizeof(text), "功率:%luW", (unsigned long)power_w);
        else if(!values_valid)
            (void)snprintf(text, sizeof(text), "功率:--");
        else
            (void)snprintf(text, sizeof(text), "功率:超限");
        pv_page_line((uint8_t)(base + 3u), 12u, y + 20u, 108u, text,
                     communication_ready ? COLOR_GREEN : COLOR_GRAY);

        if(values_valid)
            (void)snprintf(text, sizeof(text), "累计:%lu.%04lu kWh",
                           (unsigned long)(energies[route] / 10000u),
                           (unsigned long)(energies[route] % 10000u));
        else
            (void)snprintf(text, sizeof(text), "累计:-- kWh");
        pv_page_line((uint8_t)(base + 4u), 128u, y + 20u, 175u, text,
                     communication_ready ? COLOR_GREEN : COLOR_GRAY);

        if(!pv->valid)
            (void)snprintf(text, sizeof(text), "PV%u告警:通讯无效", (unsigned int)(route + 1u));
        else if(!fixed->valid || fixed->module_init_status != 1u)
            (void)snprintf(text, sizeof(text), "PV%u告警:初始化中", (unsigned int)(route + 1u));
        else
            (void)snprintf(text, sizeof(text), "PV%u告警:%04X", (unsigned int)(route + 1u), alarms[route]);
        pv_page_line((uint8_t)(base + 5u), 12u, y + 37u, 290u, text,
                     !communication_ready ? COLOR_GRAY :
                     (values_valid && alarms[route] == 0u ? COLOR_GRAY : COLOR_ORANGE));
    }

    if(values_valid && total_w <= 999999999u)
        (void)snprintf(text, sizeof(text), "总功率:%luW 模块告警:%04X",
                       (unsigned long)total_w, pv->module_alarm);
    else if(!values_valid)
        (void)snprintf(text, sizeof(text), "总功率:-- 模块告警:-- 初始化:%s",
                       fixed->valid && fixed->module_init_status == 1u ? "完成" : "未完成");
    else
        (void)snprintf(text, sizeof(text), "总功率  超限");
    pv_page_line(21u, 18u, 218u, 287u, text,
                 communication_ready ? COLOR_GREEN : COLOR_GRAY);
}

static void display_sensor_page(void)
{
    char text[32];

    LCD_Show_String_With_Chinese(8u, 8u, "外部传感器", COLOR_YELLOW, COLOR_BLACK);
    cached_text_line(&sensor_wifi_status_line, 164u, 8u, 112u,
                     WiFi_UART4_IsConnected() ? "4G模块通讯正常" : "4G模块通讯异常",
                     WiFi_UART4_IsConnected() ? COLOR_GREEN : COLOR_RED);
    LCD_Show_String_With_Chinese(278u, 8u, "6/6", COLOR_CYAN, COLOR_BLACK);

    draw_border(8u, 38u, 312u, 198u, COLOR_WHITE);

    LCD_Show_String_With_Chinese(18u, 52u, "温度", COLOR_WHITE, COLOR_BLACK);
    format_value(text, sizeof(text), external_sensors.temperature_tenth_c, "℃");
    LCD_Show_String_With_Chinese(180u, 52u, text, COLOR_CYAN, COLOR_BLACK);

    LCD_Show_String_With_Chinese(18u, 82u, "湿度", COLOR_WHITE, COLOR_BLACK);
    format_value(text, sizeof(text), (int32_t)external_sensors.humidity_tenth_percent, "%");
    LCD_Show_String_With_Chinese(180u, 82u, text, COLOR_WHITE, COLOR_BLACK);

    LCD_Show_String_With_Chinese(18u, 112u, "风速", COLOR_WHITE, COLOR_BLACK);
    format_value(text, sizeof(text), (int32_t)external_sensors.wind_tenth_mps, "m/s");
    LCD_Show_String_With_Chinese(180u, 112u, text, COLOR_WHITE, COLOR_BLACK);

    LCD_Show_String_With_Chinese(18u, 142u, "雨水", COLOR_WHITE, COLOR_BLACK);
    LCD_Show_String_With_Chinese(180u, 142u,
                                 external_sensors.rain_detected ? "检测" : "干燥",
                                 external_sensors.rain_detected ? COLOR_BLUE : COLOR_GREEN,
                                 COLOR_BLACK);

}

static uint8_t display_inverter_status(uint8_t force)
{
    static uint8_t previous_a1 = 0xFFu;
    static uint8_t previous_b1 = 0xFFu;
    uint8_t a1 = g_inverter_modbus_data.a1_online;
    uint8_t b1 = g_inverter_modbus_data.b1_online;
    if(force || previous_a1 != a1 || previous_b1 != b1) {
        char status[48];
        (void)snprintf(status, sizeof(status), "MPPT通讯%s  逆变模块通讯%s",
                   a1 ? "正常" : "异常", b1 ? "正常" : "异常");
        cached_text_line(&inverter_status_line, 12u, 30u, 288u, status,
                         a1 && b1 ? COLOR_GREEN : COLOR_RED);
        previous_a1 = a1;
        previous_b1 = b1;
        return 1u;
    }
    return 0u;
}

static void display_inverter_data(void)
{
    char text[64];
    InverterB1Data *b1 = &g_inverter_modbus_data.b1;
    uint16_t color = b1->valid ? COLOR_CYAN : COLOR_GRAY;
    uint8_t y = 59u;

    if(b1->valid) {
        (void)snprintf(text, sizeof(text), "交流电压/总电流:%u.%uV/%u.%uA",
                       (unsigned int)(b1->ac_out_voltage_raw / 10u),
                       (unsigned int)(b1->ac_out_voltage_raw % 10u),
                       (unsigned int)(b1->ac_out_current_raw / 10u),
                       (unsigned int)(b1->ac_out_current_raw % 10u));
    } else {
        (void)snprintf(text, sizeof(text), "交流电压/总电流:--V/--A");
    }
    cached_text_line(&inverter_page_lines[0], 12u, y, 291u, text, color);
    y += 25u;

    if(b1->valid) {
        (void)snprintf(text, sizeof(text), "交流频率/总功率:%u.%uHz/%u.%uW",
                       (unsigned int)(b1->ac_out_freq_raw / 10u),
                       (unsigned int)(b1->ac_out_freq_raw % 10u),
                       (unsigned int)(b1->ac_out_power_raw / 10u),
                       (unsigned int)(b1->ac_out_power_raw % 10u));
    } else {
        (void)snprintf(text, sizeof(text), "交流频率/总功率:--Hz/--W");
    }
    cached_text_line(&inverter_page_lines[1], 12u, y, 291u, text, color);
    y += 25u;

    if(b1->valid) {
        (void)snprintf(text, sizeof(text), "充电枪电流/功率:%u.%uA/%u.%uW",
                       (unsigned int)(b1->charge_gun_current_raw / 10u),
                       (unsigned int)(b1->charge_gun_current_raw % 10u),
                       (unsigned int)(b1->charge_gun_power_raw / 10u),
                       (unsigned int)(b1->charge_gun_power_raw % 10u));
    } else {
        (void)snprintf(text, sizeof(text), "充电枪电流/功率:--A/--W");
    }
    cached_text_line(&inverter_page_lines[2], 12u, y, 291u, text, color);
    y += 25u;

    if(b1->valid) {
        (void)snprintf(text, sizeof(text), "系统告警状态:0x%04X", b1->system_alarm);
    } else {
        (void)snprintf(text, sizeof(text), "系统告警状态:--");
    }
    cached_text_line(&inverter_page_lines[3], 12u, y, 291u, text,
                     b1->valid ? COLOR_ORANGE : COLOR_GRAY);
    y += 25u;

    if(b1->valid) {
        (void)snprintf(text, sizeof(text), "额定电压/功率:%u.%uV/%u.%uW",
                       (unsigned int)(b1->rated_output_voltage_raw / 10u),
                       (unsigned int)(b1->rated_output_voltage_raw % 10u),
                       (unsigned int)(b1->rated_output_power_raw / 10u),
                       (unsigned int)(b1->rated_output_power_raw % 10u));
    } else {
        (void)snprintf(text, sizeof(text), "额定电压/功率:--V/--W");
    }
    cached_text_line(&inverter_page_lines[4], 12u, y, 291u, text, color);
    y += 25u;

    if(b1->valid) {
        (void)snprintf(text, sizeof(text), "额定频率/电池电压:%u.%uHz/%u.%uV",
                       (unsigned int)(b1->rated_output_freq_raw / 10u),
                       (unsigned int)(b1->rated_output_freq_raw % 10u),
                       (unsigned int)(b1->rated_battery_voltage_raw / 10u),
                       (unsigned int)(b1->rated_battery_voltage_raw % 10u));
    } else {
        (void)snprintf(text, sizeof(text), "额定频率/电池电压:--Hz/--V");
    }
    cached_text_line(&inverter_page_lines[5], 12u, y, 291u, text, color);
}

static void display_inverter_page(void)
{
    LCD_Show_String_With_Chinese(8u, 8u, "DC/AC逆变模块", COLOR_YELLOW, COLOR_BLACK);
    LCD_Show_String_With_Chinese(278u, 8u, "2/6", COLOR_CYAN, COLOR_BLACK);
    (void)display_inverter_status(1u);
    draw_border(8u, 52u, 311u, 235u, COLOR_WHITE);
    display_inverter_data();
}

static void clear_page_content(uint8_t page)
{
    (void)page;
    LCD_Fill_Fast(COLOR_BLACK);
}

static void display_page(uint8_t page)
{
    static uint8_t previous_page = 0xFFu;
    if(previous_page == 0xFFu) {
        clear_page_content(UI_PAGE_OVERVIEW);
    } else {
        clear_page_content(previous_page);
    }
    previous_page = page;
    memset(pv_page_lines, 0, sizeof(pv_page_lines));
    memset(inverter_page_lines, 0, sizeof(inverter_page_lines));
    memset(&inverter_status_line, 0, sizeof(inverter_status_line));
    memset(overview_lines, 0, sizeof(overview_lines));
    memset(&sensor_wifi_status_line, 0, sizeof(sensor_wifi_status_line));
    pv_page_layout_ready = 0u;

    switch(page) {
        case UI_PAGE_PV:
            display_pv_page();
            break;
        case UI_PAGE_BATTERY:
            display_battery_page(BATTERY_PAGE_SUMMARY, 0u);
            break;
        case UI_PAGE_BATTERY_DETAIL:
            display_battery_page(BATTERY_PAGE_DETAIL, 0u);
            break;
        case UI_PAGE_SENSOR:
            display_sensor_page();
            break;
        case UI_PAGE_INVERTER:
            display_inverter_page();
            break;
        default:
            display_overview();
            break;
    }
}

int main(void)
{
    LCD_Init();
    KEY_GPIO_Init();
    Battery_RS485_Init();
    Inverter_Modbus_Init();
    WiFi_UART4_Init();

    uint8_t current_page = UI_PAGE_OVERVIEW;
    uint8_t showing_startup = 1u;
    uint8_t key_esc_released = 1u;
    uint8_t key_up_released = 1u;
    uint8_t key_down_released = 1u;
    BatteryUiSnapshot battery_snapshot = battery_ui_snapshot();
    uint32_t shown_b1_update = 0xFFFFFFFFu;
    uint32_t shown_a1_runtime_update = 0xFFFFFFFFu;
    uint32_t shown_a1_fixed_update = 0xFFFFFFFFu;
    uint8_t shown_a1_online = 0xFFu;
    uint8_t shown_b1_online = 0xFFu;
    uint8_t shown_b1_valid = 0xFFu;
    uint8_t shown_a1_runtime_valid = 0xFFu;
    uint8_t shown_a1_fixed_valid = 0xFFu;

    LCD_Fill_Fast(COLOR_WHITE);
    LCD_Draw_4Bit_Bitmap((LCD_WIDTH - STARTUP_LOGO_WIDTH) / 2u,
                         (LCD_HEIGHT - STARTUP_LOGO_HEIGHT) / 2u,
                         STARTUP_LOGO_WIDTH, STARTUP_LOGO_HEIGHT,
                         startup_logo, startup_logo_palette);

    while(1) {
        Battery_RS485_PollService();
        Inverter_Modbus_PollService();
        WiFi_UART4_PollService();
        uint8_t page_navigation_blocked = 0u;
        if(KEY_ESC_PRESSED()) {
            if(key_esc_released) {
                delay_key_debounce();
                if(KEY_ESC_PRESSED()) {
                    key_esc_released = 0u;
                    if(showing_startup || current_page != UI_PAGE_OVERVIEW) {
                        if(showing_startup) {
                            LCD_Fill_Fast(COLOR_BLACK);
                            showing_startup = 0u;
                        }
                        current_page = UI_PAGE_OVERVIEW;
                        display_page(current_page);
                        battery_snapshot = battery_ui_snapshot();
                    }
                    key_up_released = 0u;
                    key_down_released = 0u;
                    page_navigation_blocked = 1u;
                }
            }
        } else {
            key_esc_released = 1u;
        }

        if(showing_startup) {
            delay_ms(10u);
            continue;
        }

        if(!page_navigation_blocked) {
            if(KEY_PAGEDOWN_PRESSED()) {
                if(key_down_released) {
                    delay_key_debounce();
                    if(KEY_PAGEDOWN_PRESSED()) {
                        key_down_released = 0u;
                        current_page++;
                        if(current_page >= UI_PAGE_COUNT) {
                            current_page = UI_PAGE_OVERVIEW;
                        }
                        display_page(current_page);
                    }
                }
            } else {
                key_down_released = 1u;
            }

            if(KEY_PAGEUP_PRESSED()) {
                if(key_up_released) {
                    delay_key_debounce();
                    if(KEY_PAGEUP_PRESSED()) {
                        key_up_released = 0u;
                        if(current_page == UI_PAGE_OVERVIEW) {
                            current_page = UI_PAGE_COUNT - 1u;
                        } else {
                            current_page--;
                        }
                        display_page(current_page);
                    }
                }
            } else {
                key_up_released = 1u;
            }
        }

        if(battery_ui_changed(&battery_snapshot)) {
            if(current_page == UI_PAGE_OVERVIEW) {
                display_overview_battery_data();
                display_overview_protocol_status();
            }
            battery_snapshot = battery_ui_snapshot();
        }
        if(shown_b1_update != g_inverter_modbus_data.b1.updated_at_ms ||
           shown_a1_runtime_update != g_inverter_modbus_data.a1_runtime.updated_at_ms ||
           shown_a1_fixed_update != g_inverter_modbus_data.a1_fixed.updated_at_ms ||
           shown_a1_online != g_inverter_modbus_data.a1_online ||
           shown_b1_online != g_inverter_modbus_data.b1_online ||
           shown_b1_valid != g_inverter_modbus_data.b1.valid ||
           shown_a1_runtime_valid != g_inverter_modbus_data.a1_runtime.valid ||
           shown_a1_fixed_valid != g_inverter_modbus_data.a1_fixed.valid) {
            if(current_page == UI_PAGE_OVERVIEW) {
                display_overview_protocol_data();
                display_overview_protocol_status();
            } else if(current_page == UI_PAGE_INVERTER) {
                (void)display_inverter_status(0u);
                display_inverter_data();
            } else if(current_page == UI_PAGE_PV) {
                display_pv_page();
            }
            shown_b1_update = g_inverter_modbus_data.b1.updated_at_ms;
            shown_a1_runtime_update = g_inverter_modbus_data.a1_runtime.updated_at_ms;
            shown_a1_fixed_update = g_inverter_modbus_data.a1_fixed.updated_at_ms;
            shown_a1_online = g_inverter_modbus_data.a1_online;
            shown_b1_online = g_inverter_modbus_data.b1_online;
            shown_b1_valid = g_inverter_modbus_data.b1.valid;
            shown_a1_runtime_valid = g_inverter_modbus_data.a1_runtime.valid;
            shown_a1_fixed_valid = g_inverter_modbus_data.a1_fixed.valid;
        }
        if(current_page == UI_PAGE_OVERVIEW) {
            display_overview_animation(0u);
            display_overview_protocol_status();
        } else if(current_page == UI_PAGE_SENSOR) {
            cached_text_line(&sensor_wifi_status_line, 164u, 8u, 112u,
                             WiFi_UART4_IsConnected() ? "4G模块通讯正常" : "4G模块通讯异常",
                             WiFi_UART4_IsConnected() ? COLOR_GREEN : COLOR_RED);
        }
        if(current_page == UI_PAGE_BATTERY || current_page == UI_PAGE_BATTERY_DETAIL) {
            battery_page_update(current_page == UI_PAGE_BATTERY ? BATTERY_PAGE_SUMMARY : BATTERY_PAGE_DETAIL);
        }

        delay_ms(10u);
    }
}
