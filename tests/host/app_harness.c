/*
 * Stubs for the peripheral-bound modules App/app.c and App/protocol/
 * protocol_service.c depend on. Only the functions the reachable code calls are
 * meaningful; the rest exist so the translation units link.
 *
 * uart_link_write() is the observation point: it re-parses every frame the
 * device builds and records the last one plus per-type counts, so a test asserts
 * what actually went out rather than what the device *thinks* it sent.
 */
#include "app_harness.h"

#include <string.h>

#include "app_config.h"
#include "buttons/buttons.h"
#include "display/oled_bus.h"
#include "protocol/protocol.h"
#include "uart/uart_link.h"

/* ---- UART capture ---- */
uint32_t harness_tx_frames;
uint8_t  harness_last_type;
uint8_t  harness_last_payload[128];
uint16_t harness_last_len;
uint8_t  harness_last_reason;
uint8_t  harness_status_lead_internal;
uint8_t  harness_status_lead_raw;
uint16_t harness_status_hr_bpm;
bool     harness_status_hr_valid;
uint32_t harness_hello_count;
uint32_t harness_ack_count;
uint32_t harness_nack_count;
uint32_t harness_sample_state_count;
uint8_t  harness_sample_state_running;
uint8_t  harness_sample_state_source;

/* ---- RX injection ---- */
static uint8_t s_rx_ring[256];
static uint16_t s_rx_head;
static uint16_t s_rx_tail;

void harness_inject(const uint8_t *data, uint16_t len)
{
    for (uint16_t i = 0U; i < len; i++) {
        s_rx_ring[s_rx_head] = data[i];
        s_rx_head = (uint16_t)((s_rx_head + 1U) % sizeof(s_rx_ring));
    }
}

/* ---- uart_link.h ---- */
void uart_link_init(void)
{
    s_rx_head = 0U;
    s_rx_tail = 0U;
}

void uart_link_rx_pump(void) { }

bool uart_link_read_byte(uint8_t *out)
{
    if (s_rx_tail == s_rx_head) {
        return false;
    }
    *out = s_rx_ring[s_rx_tail];
    s_rx_tail = (uint16_t)((s_rx_tail + 1U) % sizeof(s_rx_ring));
    return true;
}

uint16_t uart_link_rx_count(void)
{
    return (uint16_t)((s_rx_head - s_rx_tail) % sizeof(s_rx_ring));
}

bool uart_link_write(const uint8_t *data, uint16_t len)
{
    pkt_frame_t f;
    uint16_t consumed = 0U;

    harness_tx_frames++;
    if (pkt_parse(data, len, &f, &consumed) == PKT_OK) {
        harness_last_type = f.type;
        harness_last_len = f.length < sizeof(harness_last_payload)
                         ? f.length : (uint16_t)sizeof(harness_last_payload);
        memcpy(harness_last_payload, f.payload, harness_last_len);
        switch (f.type) {
        case PKT_HELLO:
            harness_hello_count++;
            break;
        case PKT_ACK:
            harness_ack_count++;
            break;
        case PKT_NACK:
            harness_nack_count++;
            harness_last_reason = f.payload[NACKP_REASON];
            break;
        case PKT_SAMPLE_STATE:
            harness_sample_state_count++;
            harness_sample_state_running = f.payload[SMPP_STATE];
            harness_sample_state_source = f.payload[SMPP_SOURCE];
            break;
        case PKT_STATUS:
            harness_status_lead_internal = f.payload[STP_LEAD_INTERNAL];
            harness_status_lead_raw = f.payload[STP_LEAD_RAW];
            harness_status_hr_bpm = pkt_get_u16(&f.payload[STP_HR_BPM]);
            harness_status_hr_valid =
                (pkt_get_u16(&f.payload[STP_FLAGS]) & SFLAG_HR_VALID) != 0U;
            break;
        default:
            break;
        }
    }
    return true;
}

uint32_t uart_link_tx_bytes(void) { return 0U; }
uint32_t uart_link_rx_bytes(void) { return 0U; }
uint32_t uart_link_rx_overruns(void) { return 0U; }
uint32_t uart_link_tx_failures(void) { return 0U; }

/* ---- acquisition.h ---- */
static uint16_t s_block_words[ACQ_FRAMES_PER_BLOCK * 2U];
static uint16_t s_block_frames;
static uint32_t s_block_first;
static bool     s_block_ready;

void harness_queue_block(const uint16_t *words, uint16_t frames,
                         uint32_t first_frame_index)
{
    if (frames > ACQ_FRAMES_PER_BLOCK) {
        frames = ACQ_FRAMES_PER_BLOCK;
    }
    memcpy(s_block_words, words, (size_t)frames * 2U * sizeof(uint16_t));
    s_block_frames = frames;
    s_block_first = first_frame_index;
    s_block_ready = true;
}

void harness_clear_blocks(void)
{
    s_block_frames = 0U;
    s_block_first = 0U;
    s_block_ready = false;
}

bool acquisition_start(void) { return true; }
void acquisition_stop(void) { }
bool acquisition_take_block(const uint16_t **words, uint16_t *frames,
                            uint32_t *first_frame_index)
{
    if (!s_block_ready) {
        return false;            /* no new DMA block: the reviewer's exact scenario */
    }
    s_block_ready = false;
    if (words != NULL)   { *words = s_block_words; }
    if (frames != NULL)  { *frames = s_block_frames; }
    if (first_frame_index != NULL) { *first_frame_index = s_block_first; }
    return true;
}
uint32_t acquisition_dropped_blocks(void) { return 0U; }
uint32_t acquisition_frames_produced(void) { return s_block_first + s_block_frames; }
bool acquisition_is_running(void) { return true; }
bool acquisition_calibrated(void) { return true; }

/* ---- buttons.h ---- */
void buttons_init(void) { }
void buttons_scan(uint32_t now_ms) { (void)now_ms; }
uint8_t buttons_raw_mask(void) { return 0U; }
bool buttons_is_down(button_id_t id) { (void)id; return false; }

/* ---- display/oled_bus.h ---- */
volatile uint16_t oled_bus_address_8bit;
volatile uint8_t  oled_bus_column_offset;
volatile uint8_t  oled_bus_controller;
volatile bool     oled_bus_scanned;
void oled_bus_apply_profile(oled_controller_t controller) { (void)controller; }
bool oled_bus_scan(void) { return false; }
const uint8_t *oled_bus_init_sequence(uint16_t *len_out) { *len_out = 0U; return NULL; }
uint8_t oled_bus_address_7bit(void) { return 0U; }

/* ---- ui/ui_app.h ---- */
void ui_app_init(void) { }
void ui_app_update(uint32_t now_ms) { (void)now_ms; }
void ui_app_push_waveform(int16_t display_value, uint32_t sample_index)
{
    (void)display_value; (void)sample_index;
}
bool ui_app_on_ecg_page(void) { return false; }
void ui_app_goto_ecg(void) { }
bool ui_app_display_present(void) { return false; }

/* ---- alarm/buzzer.h ---- */
void buzzer_init(void) { }
void buzzer_poll(uint32_t now_ms, bool alarm_active)
{
    (void)now_ms; (void)alarm_active;
}
bool buzzer_is_sounding(void) { return false; }
