#include "wifi_uart4.h"
#include "stm32f10x.h"
#include "battery_rs485.h"
#include <stdio.h>
#include <string.h>

#define WIFI_RX_BUFFER_SIZE 256u
#define WIFI_RESPONSE_SIZE 192u

typedef enum {
    WIFI_AT_PROBE_SEND = 0,
    WIFI_AT_PROBE_WAIT,
    WIFI_AT_ECHO_SEND,
    WIFI_AT_ECHO_WAIT,
    WIFI_AT_MODE_SEND,
    WIFI_AT_MODE_WAIT,
    WIFI_AT_RESET_SEND,
    WIFI_AT_RESET_WAIT,
    WIFI_AT_JOIN_SEND,
    WIFI_AT_JOIN_WAIT,
    WIFI_AT_MUX_SEND,
    WIFI_AT_MUX_WAIT,
    WIFI_AT_TCP_SEND,
    WIFI_AT_TCP_WAIT,
    WIFI_AT_PAYLOAD_CMD_SEND,
    WIFI_AT_PAYLOAD_PROMPT_WAIT,
    WIFI_AT_PAYLOAD_SEND,
    WIFI_AT_PAYLOAD_RESULT_WAIT,
    WIFI_AT_CONNECTED_IDLE
} WifiAtState;

static volatile uint8_t wifi_rx_buffer[WIFI_RX_BUFFER_SIZE];
static volatile uint16_t wifi_rx_head;
static volatile uint16_t wifi_rx_tail;
static volatile uint16_t wifi_rx_count;
static WifiAtState wifi_at_state;
static char wifi_response[WIFI_RESPONSE_SIZE];
static uint16_t wifi_response_length;
static uint32_t wifi_deadline_ms;
static uint32_t wifi_next_send_ms;
static uint8_t wifi_prompt_received;
static uint8_t wifi_tcp_connected;

static uint8_t wifi_time_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

static uint8_t wifi_response_contains(const char *token)
{
    return strstr(wifi_response, token) != NULL;
}

static void wifi_response_clear(void)
{
    wifi_response_length = 0u;
    wifi_response[0] = '\0';
    wifi_prompt_received = 0u;
}

static void wifi_response_append(uint8_t value)
{
    if(value == '>') wifi_prompt_received = 1u;
    if(value == '\0') return;
    if(wifi_response_length >= WIFI_RESPONSE_SIZE - 1u) {
        uint16_t keep = WIFI_RESPONSE_SIZE / 2u;
        memmove(wifi_response, wifi_response + wifi_response_length - keep, keep);
        wifi_response_length = keep;
    }
    wifi_response[wifi_response_length++] = (char)value;
    wifi_response[wifi_response_length] = '\0';
}

static void wifi_begin_command(const char *command, uint32_t now, uint32_t timeout_ms,
                               WifiAtState wait_state)
{
    wifi_response_clear();
    WiFi_UART4_SendString(command);
    wifi_deadline_ms = now + timeout_ms;
    wifi_at_state = wait_state;
}

static void wifi_restart_connection(uint32_t now)
{
    wifi_tcp_connected = 0u;
    wifi_response_clear();
    wifi_deadline_ms = now + 1000u;
    wifi_at_state = WIFI_AT_PROBE_SEND;
}

static uint32_t apb1_clock_hz(void) {
    static const uint8_t apb_prescalers[8] = {1u, 1u, 1u, 1u, 2u, 4u, 8u, 16u};
    uint8_t prescaler_bits = (uint8_t)((RCC->CFGR >> 8) & 0x07u);
    return SystemCoreClock / apb_prescalers[prescaler_bits];
}

void WiFi_UART4_Init(void) {
    uint32_t pclk1 = apb1_clock_hz();

    /* UART4 uses the default PC10/PC11 pins; no AFIO remapping is enabled. */
    RCC->APB2ENR |= (1u << 4);
    RCC->APB1ENR |= (1u << 19);

    GPIOC->CRH &= ~((0xFu << 8u) | (0xFu << 12u));
    GPIOC->CRH |= (0xBu << 8u) | (0x4u << 12u);

    UART4->CR1 = 0u;
    UART4->CR2 = 0u;
    UART4->CR3 = 0u;
    /* Encode fCK / (baud * 16) as BRR mantissa/fraction. */
    uint32_t brr_denominator = WIFI_UART_BAUD_RATE * 16u;
    uint32_t brr_mantissa = pclk1 / brr_denominator;
    uint32_t brr_remainder = pclk1 % brr_denominator;
    uint32_t brr_fraction = ((brr_remainder * 16u) + (brr_denominator / 2u)) /
                            brr_denominator;
    if(brr_fraction >= 16u) {
        brr_fraction = 0u;
        brr_mantissa++;
    }
    UART4->BRR = (brr_mantissa << 4) | brr_fraction;
    UART4->SR = 0u;
    UART4->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE;

    wifi_rx_head = 0u;
    wifi_rx_tail = 0u;
    wifi_rx_count = 0u;
    wifi_response_clear();
    wifi_at_state = WIFI_AT_PROBE_SEND;
    wifi_deadline_ms = 0u;
    wifi_next_send_ms = 0u;
    wifi_tcp_connected = 0u;

    NVIC_SetPriority(UART4_IRQn, 4u);
    NVIC_EnableIRQ(UART4_IRQn);
}

void WiFi_UART4_SendBytes(const uint8_t *data, uint16_t length) {
    for(uint16_t i = 0u; i < length; i++) {
        while((UART4->SR & USART_SR_TXE) == 0u) {
        }
        UART4->DR = data[i];
    }
    while((UART4->SR & USART_SR_TC) == 0u) {
    }
}

void WiFi_UART4_SendString(const char *text) {
    uint16_t length = 0u;
    while(text[length] != '\0') {
        length++;
    }
    WiFi_UART4_SendBytes((const uint8_t *)text, length);
}

void WiFi_UART4_PollService(void)
{
    static const uint8_t payload[] = "hello\xEF\xBC\x8C" "czx";
    static const char join_command[] = "AT+CWJAP=\"ZNC_office\",\"znc202109\"\r\n";
    uint8_t received[64];
    uint16_t count = WiFi_UART4_ReadBytes(received, sizeof(received));
    uint32_t now = Battery_RS485_GetTickMs();

    for(uint16_t i = 0u; i < count; i++) wifi_response_append(received[i]);

    if(wifi_tcp_connected &&
       (wifi_response_contains("CLOSED") || wifi_response_contains("WIFI DISCONNECT") ||
        wifi_response_contains("SEND FAIL"))) {
        wifi_restart_connection(now);
    }

    switch(wifi_at_state) {
        case WIFI_AT_PROBE_SEND:
            if(wifi_time_reached(now, wifi_deadline_ms))
                wifi_begin_command("AT\r\n", now, 700u, WIFI_AT_PROBE_WAIT);
            break;
        case WIFI_AT_PROBE_WAIT:
            if(wifi_response_contains("OK")) wifi_at_state = WIFI_AT_ECHO_SEND;
            else if(wifi_time_reached(now, wifi_deadline_ms)) {
                wifi_deadline_ms = now + 250u;
                wifi_at_state = WIFI_AT_PROBE_SEND;
            }
            break;
        case WIFI_AT_ECHO_SEND:
            wifi_begin_command("ATE0\r\n", now, 1000u, WIFI_AT_ECHO_WAIT);
            break;
        case WIFI_AT_ECHO_WAIT:
            if(wifi_response_contains("OK")) wifi_at_state = WIFI_AT_MODE_SEND;
            else if(wifi_response_contains("ERROR") || wifi_time_reached(now, wifi_deadline_ms))
                wifi_restart_connection(now);
            break;
        case WIFI_AT_MODE_SEND:
            wifi_begin_command("AT+CWMODE=1\r\n", now, 1500u, WIFI_AT_MODE_WAIT);
            break;
        case WIFI_AT_MODE_WAIT:
            if(wifi_response_contains("OK")) wifi_at_state = WIFI_AT_RESET_SEND;
            else if(wifi_response_contains("ERROR") || wifi_time_reached(now, wifi_deadline_ms))
                wifi_restart_connection(now);
            break;
        case WIFI_AT_RESET_SEND:
            wifi_begin_command("AT+RST\r\n", now, 8000u, WIFI_AT_RESET_WAIT);
            break;
        case WIFI_AT_RESET_WAIT:
            if(wifi_response_contains("ready")) wifi_at_state = WIFI_AT_JOIN_SEND;
            else if(wifi_time_reached(now, wifi_deadline_ms)) wifi_restart_connection(now);
            break;
        case WIFI_AT_JOIN_SEND:
            wifi_begin_command(join_command, now, 25000u, WIFI_AT_JOIN_WAIT);
            break;
        case WIFI_AT_JOIN_WAIT:
            if(wifi_response_contains("WIFI GOT IP") || wifi_response_contains("OK"))
                wifi_at_state = WIFI_AT_MUX_SEND;
            else if(wifi_response_contains("FAIL") || wifi_response_contains("ERROR") ||
                    wifi_time_reached(now, wifi_deadline_ms))
                wifi_restart_connection(now);
            break;
        case WIFI_AT_MUX_SEND:
            wifi_begin_command("AT+CIPMUX=0\r\n", now, 1500u, WIFI_AT_MUX_WAIT);
            break;
        case WIFI_AT_MUX_WAIT:
            if(wifi_response_contains("OK")) wifi_at_state = WIFI_AT_TCP_SEND;
            else if(wifi_response_contains("ERROR") || wifi_time_reached(now, wifi_deadline_ms))
                wifi_restart_connection(now);
            break;
        case WIFI_AT_TCP_SEND:
            wifi_begin_command("AT+CIPSTART=\"TCP\",\"172.16.12.17\",710\r\n",
                               now, 15000u, WIFI_AT_TCP_WAIT);
            break;
        case WIFI_AT_TCP_WAIT:
            if(wifi_response_contains("ALREADY CONNECT") || wifi_response_contains("CONNECT")) {
                wifi_tcp_connected = 1u;
                wifi_response_clear();
                wifi_next_send_ms = now + 5000u;
                wifi_at_state = WIFI_AT_CONNECTED_IDLE;
            } else if(wifi_response_contains("ERROR") || wifi_response_contains("FAIL") ||
                      wifi_time_reached(now, wifi_deadline_ms)) {
                wifi_restart_connection(now);
            }
            break;
        case WIFI_AT_CONNECTED_IDLE:
            if(wifi_time_reached(now, wifi_next_send_ms))
                wifi_at_state = WIFI_AT_PAYLOAD_CMD_SEND;
            break;
        case WIFI_AT_PAYLOAD_CMD_SEND: {
            char command[32];
            (void)snprintf(command, sizeof(command), "AT+CIPSEND=%u\r\n",
                           (unsigned int)(sizeof(payload) - 1u));
            wifi_begin_command(command, now, 3000u, WIFI_AT_PAYLOAD_PROMPT_WAIT);
            break;
        }
        case WIFI_AT_PAYLOAD_PROMPT_WAIT:
            if(wifi_prompt_received) wifi_at_state = WIFI_AT_PAYLOAD_SEND;
            else if(wifi_response_contains("ERROR") || wifi_time_reached(now, wifi_deadline_ms))
                wifi_restart_connection(now);
            break;
        case WIFI_AT_PAYLOAD_SEND:
            WiFi_UART4_SendBytes(payload, (uint16_t)(sizeof(payload) - 1u));
            wifi_deadline_ms = now + 5000u;
            wifi_at_state = WIFI_AT_PAYLOAD_RESULT_WAIT;
            break;
        case WIFI_AT_PAYLOAD_RESULT_WAIT:
            if(wifi_response_contains("SEND OK")) {
                wifi_response_clear();
                wifi_next_send_ms = now + 5000u;
                wifi_at_state = WIFI_AT_CONNECTED_IDLE;
            } else if(wifi_response_contains("ERROR") || wifi_time_reached(now, wifi_deadline_ms)) {
                wifi_restart_connection(now);
            }
            break;
        default:
            wifi_restart_connection(now);
            break;
    }
}

uint8_t WiFi_UART4_IsConnected(void)
{
    return wifi_tcp_connected;
}

uint16_t WiFi_UART4_Available(void) {
    return wifi_rx_count;
}

uint16_t WiFi_UART4_ReadBytes(uint8_t *data, uint16_t length) {
    uint16_t read_count = 0u;
    NVIC_DisableIRQ(UART4_IRQn);
    while(read_count < length && wifi_rx_count != 0u) {
        data[read_count++] = wifi_rx_buffer[wifi_rx_tail];
        wifi_rx_tail++;
        if(wifi_rx_tail >= WIFI_RX_BUFFER_SIZE) {
            wifi_rx_tail = 0u;
        }
        wifi_rx_count--;
    }
    NVIC_EnableIRQ(UART4_IRQn);
    return read_count;
}

void UART4_IRQHandler(void) {
    uint32_t status = UART4->SR;

    if((status & USART_SR_RXNE) != 0u) {
        uint8_t value = (uint8_t)UART4->DR;
        if(wifi_rx_count < WIFI_RX_BUFFER_SIZE) {
            wifi_rx_buffer[wifi_rx_head] = value;
            wifi_rx_head++;
            if(wifi_rx_head >= WIFI_RX_BUFFER_SIZE) {
                wifi_rx_head = 0u;
            }
            wifi_rx_count++;
        }
    } else if((status & (USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) != 0u) {
        (void)UART4->DR;
    }
}
