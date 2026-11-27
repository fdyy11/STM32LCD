#include "inverter_modbus.h"
#include <stddef.h>

#define INVERTER_A1_FIXED_START       0x0001u
#define INVERTER_A1_FIXED_COUNT       9u
#define INVERTER_A1_RUNTIME_START     0x0020u
#define INVERTER_A1_RUNTIME_COUNT     19u
#define INVERTER_B1_START             0x0000u
#define INVERTER_B1_COUNT             17u
#define INVERTER_RX_BUFFER_SIZE       64u
#define INVERTER_TIMEOUT_MS           300u
#define INVERTER_RETRY_LIMIT          2u
#define INVERTER_FRAME_GAP_MS         4u
#define INVERTER_REQUEST_INTERVAL_MS  500u
#define INVERTER_FIXED_EVERY_JOBS     10u
#define INVERTER_DIR_PIN              1u
#define INVERTER_DIR_HIGH_IS_TX       1u

typedef enum {
    JOB_B1_FULL = 0,
    JOB_A1_RUNTIME,
    JOB_A1_FIXED
} InverterJob;

typedef enum {
    POLL_IDLE = 0,
    POLL_WAIT_RESPONSE,
    POLL_FRAME_GAP
} InverterPollState;

typedef enum {
    PARSE_OK = 0,
    PARSE_BAD_FRAME,
    PARSE_BAD_CRC,
    PARSE_EXCEPTION
} ParseResult;

InverterModbusData g_inverter_modbus_data;

static volatile uint32_t inverter_tick_ms;
static volatile uint8_t rx_buffer[INVERTER_RX_BUFFER_SIZE];
static volatile uint16_t rx_count;
static volatile uint32_t rx_last_byte_ms;
static volatile uint8_t rx_receiving;
static volatile uint8_t rx_overflow;
static InverterPollState poll_state;
static InverterJob current_job;
static uint8_t base_job_index;
static uint8_t jobs_since_fixed;
static uint8_t retry_count;
static uint32_t next_action_ms;
static uint32_t request_sent_ms;
static uint32_t last_bus_activity_ms;

static uint8_t time_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

static uint32_t apb1_clock_hz(void)
{
    static const uint8_t apb_prescalers[8] = {1u, 1u, 1u, 1u, 2u, 4u, 8u, 16u};
    uint8_t prescaler_bits = (uint8_t)((RCC->CFGR >> 8) & 0x07u);
    return SystemCoreClock / apb_prescalers[prescaler_bits];
}

static uint16_t modbus_crc16(const uint8_t *buffer, uint16_t length)
{
    uint16_t crc = 0xFFFFu;
    for(uint16_t i = 0u; i < length; i++) {
        crc ^= buffer[i];
        for(uint8_t bit = 0u; bit < 8u; bit++) {
            crc = (crc & 1u) != 0u ? (uint16_t)((crc >> 1) ^ 0xA001u)
                                   : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

static uint16_t be16(const uint8_t *data)
{
    return (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
}

static int16_t be16s(const uint8_t *data)
{
    uint16_t value = be16(data);
    return value < 0x8000u ? (int16_t)value : (int16_t)((int32_t)value - 65536);
}

static uint32_t be32_high_word_first(const uint8_t *data)
{
    return ((uint32_t)be16(data) << 16) | be16(data + 2);
}

static void set_receive_mode(void)
{
#if INVERTER_DIR_HIGH_IS_TX
    GPIOA->BSRR = 1u << (INVERTER_DIR_PIN + 16u);
#else
    GPIOA->BSRR = 1u << INVERTER_DIR_PIN;
#endif
}

static void set_transmit_mode(void)
{
#if INVERTER_DIR_HIGH_IS_TX
    GPIOA->BSRR = 1u << INVERTER_DIR_PIN;
#else
    GPIOA->BSRR = 1u << (INVERTER_DIR_PIN + 16u);
#endif
}

static uint8_t wait_uart_flag(uint32_t flag)
{
    uint32_t guard = 300000u;
    while((USART2->SR & flag) == 0u && guard != 0u) {
        guard--;
    }
    return (uint8_t)(guard != 0u);
}

static uint16_t build_read03(uint8_t *frame, uint8_t slave,
                             uint16_t start, uint16_t count)
{
    uint16_t crc;
    frame[0] = slave;
    frame[1] = 0x03u;
    frame[2] = (uint8_t)(start >> 8);
    frame[3] = (uint8_t)start;
    frame[4] = (uint8_t)(count >> 8);
    frame[5] = (uint8_t)count;
    crc = modbus_crc16(frame, 6u);
    frame[6] = (uint8_t)crc;
    frame[7] = (uint8_t)(crc >> 8);
    return 8u;
}

static void job_request(InverterJob job, uint8_t *slave,
                        uint16_t *start, uint16_t *count)
{
    if(job == JOB_B1_FULL) {
        *slave = INVERTER_MODBUS_ADDR_B1;
        *start = INVERTER_B1_START;
        *count = INVERTER_B1_COUNT;
    } else if(job == JOB_A1_RUNTIME) {
        *slave = INVERTER_MODBUS_ADDR_A1;
        *start = INVERTER_A1_RUNTIME_START;
        *count = INVERTER_A1_RUNTIME_COUNT;
    } else {
        *slave = INVERTER_MODBUS_ADDR_A1;
        *start = INVERTER_A1_FIXED_START;
        *count = INVERTER_A1_FIXED_COUNT;
    }
}

static uint8_t send_current_request(void)
{
    uint8_t frame[8];
    uint8_t slave;
    uint16_t start;
    uint16_t count;
    uint16_t length;

    job_request(current_job, &slave, &start, &count);
    length = build_read03(frame, slave, start, count);

    NVIC_DisableIRQ(USART2_IRQn);
    rx_count = 0u;
    rx_receiving = 0u;
    rx_overflow = 0u;
    NVIC_EnableIRQ(USART2_IRQn);

    set_transmit_mode();
    for(volatile uint32_t setup = 0u; setup < 100u; setup++) {
        __asm__("nop");
    }
    for(uint16_t i = 0u; i < length; i++) {
        if(!wait_uart_flag(USART_SR_TXE)) {
            set_receive_mode();
            g_inverter_modbus_data.last_error = INVERTER_MODBUS_ERROR_TX_TIMEOUT;
            return 0u;
        }
        USART2->DR = frame[i];
    }
    if(!wait_uart_flag(USART_SR_TC)) {
        set_receive_mode();
        g_inverter_modbus_data.last_error = INVERTER_MODBUS_ERROR_TX_TIMEOUT;
        return 0u;
    }
    set_receive_mode();
    last_bus_activity_ms = inverter_tick_ms;
    request_sent_ms = inverter_tick_ms;
    next_action_ms = request_sent_ms + INVERTER_TIMEOUT_MS;
    poll_state = POLL_WAIT_RESPONSE;
    g_inverter_modbus_data.last_slave = slave;
    return 1u;
}

static uint16_t expected_register_count(void)
{
    if(current_job == JOB_B1_FULL) return INVERTER_B1_COUNT;
    if(current_job == JOB_A1_RUNTIME) return INVERTER_A1_RUNTIME_COUNT;
    return INVERTER_A1_FIXED_COUNT;
}

static uint8_t active_slave(void)
{
    return current_job == JOB_B1_FULL ? INVERTER_MODBUS_ADDR_B1 : INVERTER_MODBUS_ADDR_A1;
}

static ParseResult validate_response(const uint8_t *frame, uint16_t length,
                                     const uint8_t **data_out)
{
    uint16_t expected_bytes = (uint16_t)(expected_register_count() * 2u);
    uint16_t crc_calculated;
    uint16_t crc_received;

    if(length < 5u || frame[0] != active_slave()) return PARSE_BAD_FRAME;
    if(frame[1] == 0x83u) {
        if(length != 5u) return PARSE_BAD_FRAME;
        crc_calculated = modbus_crc16(frame, 3u);
        crc_received = (uint16_t)frame[3] | ((uint16_t)frame[4] << 8);
        if(crc_calculated != crc_received) return PARSE_BAD_CRC;
        g_inverter_modbus_data.last_exception_code = frame[2];
        return PARSE_EXCEPTION;
    }
    if(frame[1] != 0x03u || frame[2] != expected_bytes ||
       length != (uint16_t)(5u + expected_bytes)) {
        return PARSE_BAD_FRAME;
    }
    crc_calculated = modbus_crc16(frame, (uint16_t)(3u + expected_bytes));
    crc_received = (uint16_t)frame[3u + expected_bytes] |
                   ((uint16_t)frame[4u + expected_bytes] << 8);
    if(crc_calculated != crc_received) return PARSE_BAD_CRC;
    *data_out = &frame[3];
    return PARSE_OK;
}

static void parse_b1(const uint8_t *data)
{
    InverterB1Data *b1 = &g_inverter_modbus_data.b1;
    b1->ambient_temp_raw = be16s(data + 0);
    b1->battery_voltage_raw = be16s(data + 2);
    b1->bus_voltage_raw = be16(data + 4);
    b1->llc_voltage_raw = be16(data + 6);
    b1->ac_out_voltage_raw = be16(data + 8);
    b1->ac_out_freq_raw = be16(data + 10);
    b1->ac_out_current_raw = be16(data + 12);
    b1->ac_out_power_raw = be16(data + 14);
    b1->charge_gun_current_raw = be16(data + 16);
    b1->charge_gun_power_raw = be16(data + 18);
    b1->system_alarm = be16(data + 20);
    b1->software_version = be16(data + 22);
    b1->hardware_version = be16(data + 24);
    b1->rated_output_power_raw = be16(data + 26);
    b1->rated_output_voltage_raw = be16(data + 28);
    b1->rated_output_freq_raw = be16(data + 30);
    b1->rated_battery_voltage_raw = be16(data + 32);
    b1->valid = 1u;
    b1->updated_at_ms = inverter_tick_ms;
}

static void parse_a1_fixed(const uint8_t *data)
{
    InverterA1FixedData *fixed = &g_inverter_modbus_data.a1_fixed;
    fixed->hardware_version = be16(data + 0);
    fixed->software_version = be16(data + 2);
    fixed->insulation_11_raw = be16(data + 4);
    fixed->insulation_12_raw = be16(data + 6);
    fixed->insulation_21_raw = be16(data + 8);
    fixed->pv1_current_offset_raw = be16(data + 10);
    fixed->pv2_current_offset_raw = be16(data + 12);
    fixed->pv3_current_offset_raw = be16(data + 14);
    fixed->module_init_status = be16(data + 16);
    fixed->valid = 1u;
    fixed->updated_at_ms = inverter_tick_ms;
}

static void parse_a1_runtime(const uint8_t *data)
{
    InverterA1RuntimeData *runtime = &g_inverter_modbus_data.a1_runtime;
    runtime->temp1_raw = be16s(data + 0);
    runtime->temp2_raw = be16s(data + 2);
    runtime->pv1_voltage_raw = be16(data + 4);
    runtime->pv1_current_raw = be16(data + 6);
    runtime->pv2_voltage_raw = be16(data + 8);
    runtime->pv2_current_raw = be16(data + 10);
    runtime->pv3_voltage_raw = be16(data + 12);
    runtime->pv3_current_raw = be16(data + 14);
    runtime->mppt_output_voltage_raw = be16(data + 16);
    runtime->pv1_alarm = be16(data + 18);
    runtime->pv2_alarm = be16(data + 20);
    runtime->pv3_alarm = be16(data + 22);
    runtime->module_alarm = be16(data + 24);
    runtime->pv1_energy_raw = be32_high_word_first(data + 26);
    runtime->pv2_energy_raw = be32_high_word_first(data + 30);
    runtime->pv3_energy_raw = be32_high_word_first(data + 34);
    runtime->valid = 1u;
    runtime->updated_at_ms = inverter_tick_ms;
}

static void mark_failure(void)
{
    InverterModbusData *state = &g_inverter_modbus_data;
    if(current_job == JOB_B1_FULL) {
        state->b1.valid = 0u;
        if(state->b1_consecutive_failures < 0xFFu) state->b1_consecutive_failures++;
        if(state->b1_consecutive_failures >= 3u) state->b1_online = 0u;
    } else {
        if(current_job == JOB_A1_RUNTIME) state->a1_runtime.valid = 0u;
        else state->a1_fixed.valid = 0u;
        if(state->a1_consecutive_failures < 0xFFu) state->a1_consecutive_failures++;
        if(state->a1_consecutive_failures >= 3u) state->a1_online = 0u;
    }
}

static void advance_job(uint32_t now)
{
    if(current_job != JOB_A1_FIXED) {
        jobs_since_fixed++;
        base_job_index ^= 1u;
    }
    retry_count = 0u;
    poll_state = POLL_IDLE;
    if(jobs_since_fixed >= INVERTER_FIXED_EVERY_JOBS) {
        current_job = JOB_A1_FIXED;
        jobs_since_fixed = 0u;
    } else {
        current_job = base_job_index == 0u ? JOB_B1_FULL : JOB_A1_RUNTIME;
    }
    next_action_ms = now + INVERTER_REQUEST_INTERVAL_MS;
}

static void process_received_frame(const uint8_t *frame, uint16_t length, uint32_t now)
{
    const uint8_t *data = NULL;
    ParseResult result = validate_response(frame, length, &data);
    InverterModbusData *state = &g_inverter_modbus_data;

    if(result != PARSE_OK) {
        if(result == PARSE_BAD_CRC) {
            state->crc_error_count++;
            state->last_error = INVERTER_MODBUS_ERROR_CRC;
        } else if(result == PARSE_EXCEPTION) {
            state->exception_count++;
            state->last_error = INVERTER_MODBUS_ERROR_EXCEPTION;
        } else {
            state->frame_error_count++;
            state->last_error = INVERTER_MODBUS_ERROR_FRAME;
        }
        if(retry_count < INVERTER_RETRY_LIMIT) {
            retry_count++;
            poll_state = POLL_FRAME_GAP;
            next_action_ms = now + INVERTER_FRAME_GAP_MS;
        } else {
            mark_failure();
            advance_job(now);
        }
        return;
    }

    if(current_job == JOB_B1_FULL) {
        parse_b1(data);
        state->b1_online = 1u;
        state->b1_consecutive_failures = 0u;
    } else if(current_job == JOB_A1_RUNTIME) {
        parse_a1_runtime(data);
        state->a1_online = 1u;
        state->a1_consecutive_failures = 0u;
    } else {
        parse_a1_fixed(data);
        state->a1_online = 1u;
        state->a1_consecutive_failures = 0u;
    }
    state->successful_responses++;
    state->last_error = INVERTER_MODBUS_ERROR_NONE;
    advance_job(now);
}

void Inverter_Modbus_Init(void)
{
    uint32_t pclk1 = apb1_clock_hz();
    uint32_t denominator = INVERTER_MODBUS_BAUD_RATE * 16u;
    uint32_t mantissa;
    uint32_t remainder;
    uint32_t fraction;

    /* Default USART2 mapping is PA2 TX / PA3 RX; do not touch AFIO->MAPR. */
    RCC->APB2ENR |= (1u << 2);
    RCC->APB1ENR |= (1u << 17);
    GPIOA->CRL &= ~((0xFu << 4u) | (0xFu << 8u) | (0xFu << 12u));
    GPIOA->CRL |= (0x3u << 4u) | (0xBu << 8u) | (0x4u << 12u);
    set_receive_mode();

    RCC->APB1RSTR |= (1u << 17);
    RCC->APB1RSTR &= ~(1u << 17);
    USART2->CR1 = 0u;
    USART2->CR2 = 0u;
    USART2->CR3 = 0u;
    mantissa = pclk1 / denominator;
    remainder = pclk1 % denominator;
    fraction = ((remainder * 16u) + denominator / 2u) / denominator;
    if(fraction >= 16u) {
        fraction = 0u;
        mantissa++;
    }
    USART2->BRR = (mantissa << 4) | fraction;
    (void)USART2->SR;
    (void)USART2->DR;
    USART2->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE;

    rx_count = 0u;
    rx_receiving = 0u;
    rx_overflow = 0u;
    inverter_tick_ms = 0u;
    current_job = JOB_A1_FIXED;
    base_job_index = 0u;
    jobs_since_fixed = 0u;
    retry_count = 0u;
    poll_state = POLL_IDLE;
    next_action_ms = INVERTER_FRAME_GAP_MS + 100u;
    last_bus_activity_ms = 0u;
    NVIC_SetPriority(USART2_IRQn, 4u);
    NVIC_EnableIRQ(USART2_IRQn);
}

void Inverter_Modbus_SysTickHandler(void)
{
    inverter_tick_ms++;
}

void USART2_IRQHandler(void)
{
    uint32_t status = USART2->SR;
    if((status & USART_SR_RXNE) != 0u) {
        uint8_t value = (uint8_t)USART2->DR;
        if(rx_count < INVERTER_RX_BUFFER_SIZE) {
            rx_buffer[rx_count++] = value;
            rx_last_byte_ms = inverter_tick_ms;
            rx_receiving = 1u;
        } else {
            rx_overflow = 1u;
            rx_receiving = 0u;
        }
    } else if((status & (USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) != 0u) {
        (void)USART2->DR;
        rx_overflow = 1u;
        rx_receiving = 0u;
    }
}

void Inverter_Modbus_PollService(void)
{
    uint32_t now = inverter_tick_ms;

    if(poll_state == POLL_WAIT_RESPONSE && rx_receiving &&
       (uint32_t)(now - rx_last_byte_ms) >= INVERTER_FRAME_GAP_MS) {
        uint8_t frame[INVERTER_RX_BUFFER_SIZE];
        uint16_t length;
        uint8_t overflow;
        NVIC_DisableIRQ(USART2_IRQn);
        length = rx_count;
        overflow = rx_overflow;
        if(length > INVERTER_RX_BUFFER_SIZE) length = INVERTER_RX_BUFFER_SIZE;
        for(uint16_t i = 0u; i < length; i++) frame[i] = rx_buffer[i];
        rx_count = 0u;
        rx_receiving = 0u;
        rx_overflow = 0u;
        NVIC_EnableIRQ(USART2_IRQn);
        if(overflow) {
            g_inverter_modbus_data.frame_error_count++;
            g_inverter_modbus_data.last_error = INVERTER_MODBUS_ERROR_FRAME;
            if(retry_count < INVERTER_RETRY_LIMIT) {
                retry_count++;
                poll_state = POLL_FRAME_GAP;
                next_action_ms = now + INVERTER_FRAME_GAP_MS;
            } else {
                mark_failure();
                advance_job(now);
            }
        } else {
            process_received_frame(frame, length, now);
        }
        return;
    }

    if(poll_state == POLL_WAIT_RESPONSE && time_reached(now, next_action_ms)) {
        g_inverter_modbus_data.timeout_count++;
        g_inverter_modbus_data.last_error = INVERTER_MODBUS_ERROR_TIMEOUT;
        if(retry_count < INVERTER_RETRY_LIMIT) {
            retry_count++;
            poll_state = POLL_FRAME_GAP;
            next_action_ms = now + INVERTER_FRAME_GAP_MS;
        } else {
            mark_failure();
            advance_job(now);
        }
        return;
    }

    if(poll_state == POLL_FRAME_GAP && time_reached(now, next_action_ms) &&
       (uint32_t)(now - last_bus_activity_ms) >= INVERTER_FRAME_GAP_MS) {
        (void)send_current_request();
        if(poll_state != POLL_WAIT_RESPONSE) {
            if(retry_count < INVERTER_RETRY_LIMIT) {
                retry_count++;
                next_action_ms = now + INVERTER_FRAME_GAP_MS;
            } else {
                mark_failure();
                advance_job(now);
            }
        }
        return;
    }

    if(poll_state == POLL_IDLE && time_reached(now, next_action_ms)) {
        if((uint32_t)(now - last_bus_activity_ms) < INVERTER_FRAME_GAP_MS) return;
        poll_state = POLL_FRAME_GAP;
        next_action_ms = now + INVERTER_FRAME_GAP_MS;
    }
}
