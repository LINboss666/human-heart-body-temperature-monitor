/*
 * Test doubles for the peripheral-bound modules that App/app.c and
 * App/protocol/protocol_service.c call, so the real lead poll, the real STATUS
 * serializer and the real command handler can be exercised on the host with
 * gc-sections dropping the genuinely hardware-bound paths.
 *
 * uart_link_write() parses every frame it is handed and records the last one,
 * so a test can assert what the device actually put on the wire after driving
 * lead_poll() / send_status() / handle_frame().
 */
#ifndef APP_HARNESS_H
#define APP_HARNESS_H

#include <stdbool.h>
#include <stdint.h>

#include "stm32f1xx_hal.h"          /* GPIO types for the uart/GPIO stubs */

/* ---- UART capture surface ---- */
extern uint32_t harness_tx_frames;          /* frames written via uart_link_write */
extern uint8_t  harness_last_type;          /* pkt_type_t of the last frame */
extern uint8_t  harness_last_payload[128];
extern uint16_t harness_last_len;
extern uint8_t  harness_last_reason;        /* NACK reason, when NACK */

/* STATUS fields decoded from the most recent STATUS frame. */
extern uint8_t  harness_status_lead_internal;
extern uint8_t  harness_status_lead_raw;
extern uint16_t harness_status_hr_bpm;
extern bool     harness_status_hr_valid;

/* Counts of each packet type seen, for the HELLO-on-command assertion. */
extern uint32_t harness_hello_count;
extern uint32_t harness_ack_count;
extern uint32_t harness_nack_count;

/* PKT_SAMPLE_STATE observations: count plus the last decoded state/source. */
extern uint32_t harness_sample_state_count;
extern uint8_t  harness_sample_state_running;
extern uint8_t  harness_sample_state_source;

/* ---- RX injection (feed bytes into the protocol parser via poll) ---- */
void harness_inject(const uint8_t *data, uint16_t len);

/* ---- DMA block injection for the temperature wire test ---- */
/* Queue one interleaved [ecg, temp] block for acquisition_take_block(); a
 * single slot is enough because the loop drains one at a time. */
void harness_queue_block(const uint16_t *words, uint16_t frames,
                         uint32_t first_frame_index);
void harness_clear_blocks(void);

#endif /* APP_HARNESS_H */
