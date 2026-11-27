#ifndef INVERTER_MODBUS_H
#define INVERTER_MODBUS_H

#include "stm32f10x.h"
#include <stdint.h>

#define INVERTER_MODBUS_ADDR_A1       0xA1u
#define INVERTER_MODBUS_ADDR_B1       0xB1u
#define INVERTER_MODBUS_BAUD_RATE     9600u

typedef enum {
    INVERTER_MODBUS_ERROR_NONE = 0,
    INVERTER_MODBUS_ERROR_TIMEOUT,
    INVERTER_MODBUS_ERROR_TX_TIMEOUT,
    INVERTER_MODBUS_ERROR_FRAME,
    INVERTER_MODBUS_ERROR_CRC,
    INVERTER_MODBUS_ERROR_EXCEPTION
} InverterModbusError;

typedef struct {
    int16_t ambient_temp_raw;
    int16_t battery_voltage_raw;
    uint16_t bus_voltage_raw;
    uint16_t llc_voltage_raw;
    uint16_t ac_out_voltage_raw;
    uint16_t ac_out_freq_raw;
    uint16_t ac_out_current_raw;
    uint16_t ac_out_power_raw;
    uint16_t charge_gun_current_raw;
    uint16_t charge_gun_power_raw;
    uint16_t system_alarm;
    uint16_t software_version;
    uint16_t hardware_version;
    uint16_t rated_output_power_raw;
    uint16_t rated_output_voltage_raw;
    uint16_t rated_output_freq_raw;
    uint16_t rated_battery_voltage_raw;
    uint8_t valid;
    uint32_t updated_at_ms;
} InverterB1Data;

typedef struct {
    uint16_t hardware_version;
    uint16_t software_version;
    uint16_t insulation_11_raw;
    uint16_t insulation_12_raw;
    uint16_t insulation_21_raw;
    uint16_t pv1_current_offset_raw;
    uint16_t pv2_current_offset_raw;
    uint16_t pv3_current_offset_raw;
    uint16_t module_init_status;
    uint8_t valid;
    uint32_t updated_at_ms;
} InverterA1FixedData;

typedef struct {
    int16_t temp1_raw;
    int16_t temp2_raw;
    uint16_t pv1_voltage_raw;
    uint16_t pv1_current_raw;
    uint16_t pv2_voltage_raw;
    uint16_t pv2_current_raw;
    uint16_t pv3_voltage_raw;
    uint16_t pv3_current_raw;
    uint16_t mppt_output_voltage_raw;
    uint16_t pv1_alarm;
    uint16_t pv2_alarm;
    uint16_t pv3_alarm;
    uint16_t module_alarm;
    uint32_t pv1_energy_raw;
    uint32_t pv2_energy_raw;
    uint32_t pv3_energy_raw;
    uint8_t valid;
    uint32_t updated_at_ms;
} InverterA1RuntimeData;

typedef struct {
    InverterB1Data b1;
    InverterA1FixedData a1_fixed;
    InverterA1RuntimeData a1_runtime;
    uint8_t a1_online;
    uint8_t b1_online;
    uint8_t a1_consecutive_failures;
    uint8_t b1_consecutive_failures;
    uint8_t last_slave;
    uint8_t last_exception_code;
    InverterModbusError last_error;
    uint32_t successful_responses;
    uint32_t timeout_count;
    uint32_t frame_error_count;
    uint32_t crc_error_count;
    uint32_t exception_count;
} InverterModbusData;

extern InverterModbusData g_inverter_modbus_data;

void Inverter_Modbus_Init(void);
void Inverter_Modbus_PollService(void);
void Inverter_Modbus_SysTickHandler(void);
void USART2_IRQHandler(void);

#endif
