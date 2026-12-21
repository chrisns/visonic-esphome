// vtap: passive two-wire serial tap. See vtap.h and bench/README.md.
//
// How the work is split between the two cores:
//
//   core 0  The four capture interrupts (two UARTs, two capture channels) and nothing else
//           of ours. They are all allocated at interrupt level 3, so none of them can
//           interrupt another, and the two rings each have exactly one producer.
//   core 1  The writer task (drains the rings, builds records, feeds the USB port), the
//           ESPHome loop, and in the loopback build the test transmitter.
//
// Nothing in this file ever configures a tap pin as an output.
#include "vtap.h"

#ifdef USE_ESP32

#include "vtap_wire.h"

#include <cstdio>
#include <cstring>

#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_heap_caps.h>
#include <esp_intr_alloc.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <hal/uart_ll.h>
#include <sdkconfig.h>
#include <soc/uart_periph.h>

#ifdef VTAP_EDGES
#include <driver/mcpwm_cap.h>
#include <hal/mcpwm_ll.h>
#include <soc/mcpwm_struct.h>
#endif

#ifdef VTAP_OUT_USB_JTAG
#include <driver/usb_serial_jtag.h>
#endif

#ifdef VTAP_LOOPBACK
#include <esp_cpu.h>
#include "vtap_loopback_script.h"
#endif

#ifndef VTAP_FW_VERSION
#define VTAP_FW_VERSION "vtap 1.0.0"
#endif

namespace esphome {
namespace vtap {

using namespace vtapwire;

// ---- tuning ---------------------------------------------------------------------------

// One interrupt per received byte. With a higher threshold the UART would hold bytes back
// and several of them would share one time stamp.
static const uint8_t RX_FULL_THRESHOLD = 1;
// Safety net only: if a byte is ever left in the FIFO, this fires two byte times later.
static const uint8_t RX_TIMEOUT_SYMBOLS = 2;

static const uint32_t BYTE_RING_ITEMS = 4096;  // more than a second of bytes at 38400 baud
static const uint32_t EDGE_RING_ITEMS = 8192;  // about 0.4 s of worst-case edges at 38400 baud
static const int EDGE_ITEMS_PER_PASS = 2000;   // so the byte ring is never kept waiting long

static const uint32_t BURST_GAP_US = 3000;      // a pause this long ends a burst
static const uint32_t MIN_BURST_EDGES = 6;      // do not judge the rate on less
static const uint32_t STORM_WINDOW_US = 20000;  // edge storm guard: more than
static const uint32_t STORM_LIMIT = 4000;       // 4000 edges in 20 ms is not serial data
static const uint32_t STORM_HOLD_US = 200000;   // how long the channel then stays masked

// A record is sent when it is full or this old, whichever comes first. Sending one small
// record per pass would cost 8 bytes of framing for every 4 bytes of data, and a busy line at
// 38400 baud would then need more than the 92 kB/s the USB serial port can carry.
static const uint32_t RECORD_MAX_AGE_US = 10000;

static const uint32_t HEARTBEAT_US = 250000;
static const uint32_t HELLO_US = 5000000;

static const UBaseType_t WRITER_PRIORITY = 10;
static const UBaseType_t LOOPBACK_PRIORITY = 12;

// ---- state ----------------------------------------------------------------------------

struct WireState {
  uint8_t index;
  uint8_t pin;
  uart_port_t uart_num;
  uart_dev_t *hw;
  intr_handle_t uart_intr;

  // Written by the UART interrupt.
  volatile uint32_t bytes;
  volatile uint32_t frame_errs;
  volatile uint32_t breaks;
  volatile uint32_t fifo_ovf;
  bool after_ovf;
  bool in_break;

  // Written by the capture interrupt.
  volatile uint32_t edges;
  volatile uint32_t edge_missed;
  volatile uint32_t storms;
  volatile uint32_t last_edge_us;
  volatile uint32_t burst_seq;
  volatile uint32_t burst_edges;
  volatile uint32_t burst_min;
  volatile uint16_t hits[BaudVote::RATES];
  uint32_t last_cap;
  uint8_t last_level;
  volatile bool have_edge;
  volatile bool new_burst;
  uint32_t window_start_us;
  uint32_t window_edges;
  volatile bool storm;
  volatile uint32_t storm_since_us;

  // Written by the writer task.
  volatile uint32_t baud;
  uint32_t sent_bytes;
  uint32_t sent_edges;
  uint32_t eval_seq;
  uint32_t bit_ticks;
  uint32_t reported_ovf;
  uint32_t reported_storms;
  bool storm_reported;
  // Fallback rate follower (used only when no edges arrive for this wire).
  bool eb_open;
  bool eb_bad;
  uint8_t eb_first;
  uint8_t eb_last;
  uint8_t eb_bad_run;
  uint64_t eb_last_t;
};

struct QueuedEvent {
  uint64_t t_us;
  uint8_t code;
  uint8_t wire;
  uint32_t a, b, c;
};

static WireState wires[2];
static SpscRing<ByteItem> byte_ring;
static SpscRing<EdgeItem> edge_ring;
static QueueHandle_t event_queue = nullptr;
static uint32_t tick_hz = 0;
static uint32_t bit_ticks_tab[BaudVote::RATES];
static uint32_t bit_tol_tab[BaudVote::RATES];
static uint32_t out_baud = 921600;
static uint32_t out_stall_us = 0;
static uint8_t test_pins[2] = {0xFF, 0xFF};
static volatile bool capture_ready = false;
#ifdef VTAP_EDGES
static portMUX_TYPE storm_mux = portMUX_INITIALIZER_UNLOCKED;
#endif

static inline uint64_t now_us() { return static_cast<uint64_t>(esp_timer_get_time()); }

// Safe from a task. Events are rare, so a small queue is enough; a full queue drops the event.
static void post_event(uint8_t code, uint8_t wire, uint32_t a, uint32_t b, uint32_t c) {
  if (event_queue == nullptr)
    return;
  QueuedEvent ev{now_us(), code, wire, a, b, c};
  xQueueSend(event_queue, &ev, 0);
}

// ---- UART path ------------------------------------------------------------------------

// One call per received byte in the normal case. The time stamp is the first thing taken.
static void IRAM_ATTR uart_isr(void *arg) {
  const uint32_t t = static_cast<uint32_t>(esp_timer_get_time());
  WireState *w = static_cast<WireState *>(arg);
  uart_dev_t *hw = w->hw;

  uint32_t st = uart_ll_get_intsts_mask(hw);
  uint8_t flags = 0;
  if (st & UART_INTR_FRAM_ERR) {
    w->frame_errs = w->frame_errs + 1;
    flags |= BF_FRAME_ERR;
  }
  if (st & UART_INTR_BRK_DET) {
    w->breaks = w->breaks + 1;
    flags |= BF_BREAK;
  }
  if (st & UART_INTR_PARITY_ERR)
    flags |= BF_PARITY;
  uart_ll_clr_intsts_mask(hw, st & (UART_INTR_FRAM_ERR | UART_INTR_BRK_DET | UART_INTR_PARITY_ERR));

  if (st & UART_INTR_RXFIFO_OVF) {
    // Should never happen with one interrupt per byte. If it does, the FIFO content is not
    // trustworthy: empty it, count it, and mark the next byte.
    uart_ll_rxfifo_rst(hw);
    uart_ll_clr_intsts_mask(hw, UART_INTR_RXFIFO_OVF);
    w->fifo_ovf = w->fifo_ovf + 1;
    w->after_ovf = true;
  }

  // Clear first, then read. A byte that lands after the clear raises the interrupt again,
  // so nothing can be left behind without a wake-up.
  bool first_pass = true;
  for (;;) {
    uart_ll_clr_intsts_mask(hw, UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT);
    uint32_t n = uart_ll_get_rxfifo_len(hw);
    if (n == 0)
      break;
    uint8_t buf[32];
    if (n > sizeof(buf))
      n = sizeof(buf);
    uart_ll_read_rxfifo(hw, buf, n);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; i++) {
      // A line that is held low (far end unpowered or unplugged) reads as an endless run of
      // zero bytes with framing errors. Only the first of such a run is recorded. The rest
      // still show up in the break and framing error counters of the heartbeat.
      const bool break_zero = buf[i] == 0 && (flags & (BF_FRAME_ERR | BF_BREAK)) != 0;
      if (break_zero && w->in_break)
        continue;
      w->in_break = break_zero;
      kept++;
      ByteItem it;
      it.t_lo = t;
      it.value = buf[i];
      it.wire = w->index;
      it.flags = flags;
      if (n > 1 || !first_pass)
        it.flags |= BF_BATCHED;
      if (w->after_ovf) {
        it.flags |= BF_AFTER_OVF;
        w->after_ovf = false;
      }
      it.pad = 0;
      byte_ring.push(it);
    }
    w->bytes = w->bytes + kept;
    first_pass = false;
  }
}

static esp_err_t uart_path_start(WireState *w, uint32_t baud) {
  uart_config_t cfg{};
  cfg.baud_rate = static_cast<int>(baud);
  cfg.data_bits = UART_DATA_8_BITS;
  cfg.parity = UART_PARITY_DISABLE;
  cfg.stop_bits = UART_STOP_BITS_1;
  cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  cfg.source_clk = UART_SCLK_DEFAULT;
  esp_err_t err = uart_param_config(w->uart_num, &cfg);
  if (err != ESP_OK)
    return err;
  // Receive pin only. The transmit, RTS and CTS signals of this UART are routed nowhere.
  err = uart_set_pin(w->uart_num, UART_PIN_NO_CHANGE, w->pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  if (err != ESP_OK)
    return err;
  gpio_set_pull_mode(static_cast<gpio_num_t>(w->pin), GPIO_FLOATING);

  uart_dev_t *hw = UART_LL_GET_HW(w->uart_num);
  w->hw = hw;
  w->baud = baud;
  uart_ll_disable_intr_mask(hw, UART_LL_INTR_MASK);
  uart_ll_clr_intsts_mask(hw, UART_LL_INTR_MASK);
  uart_ll_set_rxfifo_full_thr(hw, RX_FULL_THRESHOLD);
  uart_ll_set_rx_tout(hw, RX_TIMEOUT_SYMBOLS * 10);
  uart_ll_rxfifo_rst(hw);
  // Only two level 3 interrupt lines are free on these chips and the capture channels need
  // one, so the two UARTs share the other. The status register and mask let the shared
  // dispatcher call this handler only when this UART has something pending.
  err = esp_intr_alloc_intrstatus(uart_periph_signal[w->uart_num].irq,
                                  ESP_INTR_FLAG_SHARED | ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_LEVEL3,
                                  reinterpret_cast<uint32_t>(uart_ll_get_intr_status_reg(hw)), UART_LL_INTR_MASK,
                                  uart_isr, w, &w->uart_intr);
  if (err != ESP_OK)
    return err;
  uart_ll_ena_intr_mask(hw, UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT | UART_INTR_RXFIFO_OVF |
                                UART_INTR_FRAM_ERR | UART_INTR_BRK_DET);
  return ESP_OK;
}

// ---- edge path ------------------------------------------------------------------------

#ifdef VTAP_EDGES
static mcpwm_cap_timer_handle_t cap_timer = nullptr;
static mcpwm_cap_channel_handle_t cap_chan[2] = {nullptr, nullptr};

// Runs in the capture interrupt. `cap_value` was latched by hardware at the edge itself,
// so it does not carry the interrupt latency. `now` does, and is only used to place the
// edge on the common clock and to notice pauses.
static bool IRAM_ATTR on_capture(mcpwm_cap_channel_handle_t chan, const mcpwm_capture_event_data_t *edata,
                                 void *user) {
  const uint32_t now = static_cast<uint32_t>(esp_timer_get_time());
  WireState *w = static_cast<WireState *>(user);
  const uint32_t cap = edata->cap_value;
  const uint8_t level = (edata->cap_edge == MCPWM_CAP_EDGE_POS) ? 1 : 0;

  // The driver clears the flag and then reads the latch. An edge in between is seen twice.
  if (w->have_edge && cap == w->last_cap && level == w->last_level)
    return false;

  // A floating or noisy input can toggle far faster than any serial line. Mask the channel
  // for a while so that it cannot starve the other three interrupts, and count it.
  if (static_cast<uint32_t>(now - w->window_start_us) > STORM_WINDOW_US) {
    w->window_start_us = now;
    w->window_edges = 0;
  }
  if (++w->window_edges > STORM_LIMIT) {
    portENTER_CRITICAL_ISR(&storm_mux);
    mcpwm_ll_intr_enable(&MCPWM0, MCPWM_LL_EVENT_CAPTURE(w->index), false);
    portEXIT_CRITICAL_ISR(&storm_mux);
    w->storm_since_us = now;
    w->storms = w->storms + 1;
    w->storm = true;
    return false;
  }

  const uint32_t pulse = cap - w->last_cap;
  if (w->have_edge && level == w->last_level)
    w->edge_missed = w->edge_missed + 1;  // two edges the same way: one in between was lost

  if (!w->have_edge || w->new_burst || static_cast<uint32_t>(now - w->last_edge_us) > BURST_GAP_US) {
    w->new_burst = false;
    w->burst_seq = w->burst_seq + 1;
    w->burst_edges = 0;
    w->burst_min = 0xFFFFFFFFu;
    for (int i = 0; i < BaudVote::RATES; i++)
      w->hits[i] = 0;
  } else {
    if (pulse < w->burst_min)
      w->burst_min = pulse;
    for (int i = 0; i < BaudVote::RATES; i++) {
      if (pulse + bit_tol_tab[i] >= bit_ticks_tab[i] && pulse <= bit_ticks_tab[i] + bit_tol_tab[i])
        w->hits[i] = w->hits[i] + 1;
    }
  }
  w->burst_edges = w->burst_edges + 1;
  w->last_cap = cap;
  w->last_level = level;
  w->last_edge_us = now;
  w->have_edge = true;
  w->edges = w->edges + 1;

  EdgeItem it;
  it.cap = cap;
  it.meta = ((now & 0x3FFFFFFFu) << 2) | (static_cast<uint32_t>(w->index) << 1) | level;
  edge_ring.push(it);
  return false;
}

static esp_err_t edge_path_start() {
  mcpwm_capture_timer_config_t tc{};
  tc.group_id = 0;
  tc.clk_src = MCPWM_CAPTURE_CLK_SRC_DEFAULT;
  esp_err_t err = mcpwm_new_capture_timer(&tc, &cap_timer);
  if (err != ESP_OK)
    return err;
  err = mcpwm_capture_timer_get_resolution(cap_timer, &tick_hz);
  if (err != ESP_OK)
    return err;
  for (int i = 0; i < BaudVote::RATES; i++) {
    bit_ticks_tab[i] = tick_hz / BaudVote::rate(i);
    bit_tol_tab[i] = bit_ticks_tab[i] / 8;
  }
  for (int i = 0; i < 2; i++) {
    mcpwm_capture_channel_config_t cc{};
    cc.gpio_num = wires[i].pin;
    cc.intr_priority = 3;
    cc.prescale = 1;
    cc.flags.pos_edge = 1;
    cc.flags.neg_edge = 1;
    // pull_up, pull_down and io_loop_back stay 0: the pin is a plain floating input.
    err = mcpwm_new_capture_channel(cap_timer, &cc, &cap_chan[i]);
    if (err != ESP_OK)
      return err;
    mcpwm_capture_event_callbacks_t cbs{};
    cbs.on_cap = on_capture;
    err = mcpwm_capture_channel_register_event_callbacks(cap_chan[i], &cbs, &wires[i]);
    if (err != ESP_OK)
      return err;
    err = mcpwm_capture_channel_enable(cap_chan[i]);
    if (err != ESP_OK)
      return err;
  }
  err = mcpwm_capture_timer_enable(cap_timer);
  if (err != ESP_OK)
    return err;
  return mcpwm_capture_timer_start(cap_timer);
}

// Writer task: lift the storm mask once the hold time has passed.
static void storm_service(WireState *w, uint32_t now_lo) {
  if (w->storm && !w->storm_reported) {
    post_event(EV_STORM_BEGIN, w->index, STORM_LIMIT, 0, 0);
    w->storm_reported = true;
  }
  if (w->storm && static_cast<uint32_t>(now_lo - w->storm_since_us) > STORM_HOLD_US) {
    w->have_edge = false;  // the next edge starts a fresh burst and a fresh record
    w->window_edges = 0;
    w->window_start_us = now_lo;
    w->storm = false;
    w->storm_reported = false;
    post_event(EV_STORM_END, w->index, 0, 0, 0);
    portENTER_CRITICAL(&storm_mux);
    mcpwm_ll_intr_clear_status(&MCPWM0, MCPWM_LL_EVENT_CAPTURE(w->index));
    mcpwm_ll_intr_enable(&MCPWM0, MCPWM_LL_EVENT_CAPTURE(w->index), true);
    portEXIT_CRITICAL(&storm_mux);
  }
}
#endif  // VTAP_EDGES

// ---- rate following (writer task) -------------------------------------------------------

static void retune(WireState *w, uint32_t baud, uint8_t code, uint32_t measured) {
  const uint32_t old = w->baud;
  if (uart_set_baudrate(w->uart_num, baud) != ESP_OK)
    return;
  w->baud = baud;
  post_event(code, w->index, old, baud, measured);
}

// The edge path knows the bit time of every burst. Once a burst has ended, move the UART of
// that wire to the rate the burst was sent at. The burst itself was still decoded by the
// UART at the old rate; the Mac recovers it from the edges.
static void follow_by_edges(WireState *w, uint32_t now_lo) {
#ifdef VTAP_EDGES
  if (!w->have_edge)
    return;
  const uint32_t idle = static_cast<uint32_t>(now_lo - w->last_edge_us);
  if (idle > 1000000u)
    w->new_burst = true;  // keeps the pause test honest when the 32-bit clock wraps
  const uint32_t seq = w->burst_seq;
  if (seq == w->eval_seq || idle <= BURST_GAP_US || w->burst_edges < MIN_BURST_EDGES)
    return;
  uint16_t hits[BaudVote::RATES];
  for (int i = 0; i < BaudVote::RATES; i++)
    hits[i] = w->hits[i];
  const uint32_t burst_min = w->burst_min;
  if (w->burst_seq != seq)
    return;  // a new burst began while we were reading: look again next time
  w->eval_seq = seq;
  w->bit_ticks = burst_min;
  const uint32_t pick = BaudVote::pick(hits);
  if (pick != 0 && pick != w->baud)
    retune(w, pick, EV_BAUD_BY_EDGES, burst_min);
#endif
}

// Fallback for a wire that produces bytes but no edges (edge capture off or not working).
// Serial frames on this link start with 0D and end with 0A. Two bursts in a row that do not,
// or that carry framing errors, mean the UART is at the wrong rate: try the other one.
static void errors_close_burst(WireState *w) {
  if (!w->eb_open)
    return;
  w->eb_open = false;
  bool edges_alive = false;
#ifdef VTAP_EDGES
  edges_alive = w->have_edge && static_cast<uint32_t>(static_cast<uint32_t>(w->eb_last_t) - w->last_edge_us) < 100000u;
#endif
  if (edges_alive) {
    w->eb_bad_run = 0;
    return;
  }
  const bool good = !w->eb_bad && w->eb_first == 0x0D && w->eb_last == 0x0A;
  if (good) {
    w->eb_bad_run = 0;
    return;
  }
  if (++w->eb_bad_run >= 2) {
    w->eb_bad_run = 0;
    retune(w, w->baud == 9600 ? 38400 : 9600, EV_BAUD_BY_ERRORS, 0);
  }
}

static void follow_by_errors(WireState *w, uint64_t t_us, uint8_t value, uint8_t flags) {
  if (w->eb_open && t_us - w->eb_last_t > 20000)
    errors_close_burst(w);
  if (!w->eb_open) {
    w->eb_open = true;
    w->eb_bad = false;
    w->eb_first = value;
  }
  if (flags & (BF_FRAME_ERR | BF_BREAK))
    w->eb_bad = true;
  w->eb_last = value;
  w->eb_last_t = t_us;
}

// ---- output -----------------------------------------------------------------------------

static void out_start() {
#ifdef VTAP_OUT_USB_JTAG
  usb_serial_jtag_driver_config_t cfg{};
  cfg.tx_buffer_size = 16384;
  cfg.rx_buffer_size = 256;
  usb_serial_jtag_driver_install(&cfg);
#else
  uart_config_t cfg{};
  cfg.baud_rate = static_cast<int>(out_baud);
  cfg.data_bits = UART_DATA_8_BITS;
  cfg.parity = UART_PARITY_DISABLE;
  cfg.stop_bits = UART_STOP_BITS_1;
  cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  cfg.source_clk = UART_SCLK_DEFAULT;
  // UART0 keeps its default pins (the ones wired to the USB bridge chip). It is the only
  // UART in this firmware with a transmit pin, and it is not a tap.
  uart_driver_install(UART_NUM_0, 256, 16384, 0, nullptr, 0);
  uart_param_config(UART_NUM_0, &cfg);
#endif
}

// Blocks until the record is queued. If the Mac is not reading, this waits, the rings fill
// and their drop counters say how much was lost.
static bool out_sink(void *ctx, const uint8_t *data, size_t len) {
  const int64_t t0 = esp_timer_get_time();
#ifdef VTAP_OUT_USB_JTAG
  size_t off = 0;
  while (off < len) {
    int n = usb_serial_jtag_write_bytes(data + off, len - off, pdMS_TO_TICKS(50));
    if (n > 0)
      off += static_cast<size_t>(n);
  }
#else
  uart_write_bytes(UART_NUM_0, data, len);
#endif
  const int64_t dt = esp_timer_get_time() - t0;
  if (dt > 2000)
    out_stall_us += static_cast<uint32_t>(dt);
  return true;
}

// ---- writer task --------------------------------------------------------------------------

static void fill_wire_stats(WireStats &s, WireState *w, uint32_t now_lo) {
  s.uart_baud = w->baud;
  s.bytes = w->bytes;
  s.frame_errs = w->frame_errs;
  s.breaks = w->breaks;
  s.fifo_ovf = w->fifo_ovf;
  s.edges = w->edges;
  s.edge_missed = w->edge_missed;
  s.storms = w->storms;
  s.bit_ticks = w->bit_ticks;
  s.sent_bytes = w->sent_bytes;
  s.sent_edges = w->sent_edges;
  s.level = static_cast<uint8_t>(gpio_get_level(static_cast<gpio_num_t>(w->pin)));
  s.flags = 0;
  if (w->have_edge && static_cast<uint32_t>(now_lo - w->last_edge_us) < 2000000u)
    s.flags |= 0x01;
  if (w->storm)
    s.flags |= 0x02;
}

static void writer_task(void *arg) {
  out_start();
  RecordWriter rw(out_sink, nullptr);
  BytesBuilder bytes_b[2];
  EdgesBuilder edges_b[2];
  for (uint8_t i = 0; i < 2; i++) {
    bytes_b[i].attach(&rw, i);
    edges_b[i].attach(&rw, i);
  }

  // When each of the four builders last started a record (0 = it holds nothing).
  uint64_t bytes_since[2] = {0, 0};
  uint64_t edges_since[2] = {0, 0};

  uint64_t next_hello = 0;
  uint64_t next_heartbeat = 0;
  bool first_hello = true;
  bool builders_tuned = false;
  uint32_t reported_byte_drops = 0;
  uint32_t reported_edge_drops = 0;

  for (;;) {
    const uint64_t now = now_us();
    const uint32_t now_lo = static_cast<uint32_t>(now);

    // The first hello waits (at most 2 s) for the capture start-up, so that it carries the
    // capture clock rate.
    if (now >= next_hello && (capture_ready || now > 2000000)) {
      HelloInfo h{};
      h.flags = first_hello ? HELLO_FIRST : 0;
#ifdef VTAP_EDGES
      h.flags |= HELLO_EDGES;
#endif
#ifdef VTAP_LOOPBACK
      h.flags |= HELLO_LOOPBACK;
#endif
#ifdef VTAP_OUT_USB_JTAG
      h.flags |= HELLO_USB_JTAG;
#endif
      h.t_us = now;
      h.tick_hz = tick_hz;
      h.cpu_hz = static_cast<uint32_t>(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ) * 1000000u;
      h.out_baud = out_baud;
      for (int i = 0; i < 2; i++) {
        h.tap_pin[i] = wires[i].pin;
        h.uart_baud[i] = wires[i].baud;
        h.test_pin[i] = test_pins[i];
      }
      h.rx_full_thr = RX_FULL_THRESHOLD;
      h.rx_tout_symbols = RX_TIMEOUT_SYMBOLS;
      h.byte_ring_items = static_cast<uint16_t>(byte_ring.capacity());
      h.edge_ring_items = static_cast<uint16_t>(edge_ring.capacity());
      h.reset_reason = static_cast<uint8_t>(esp_reset_reason());
#ifdef CONFIG_IDF_TARGET_ESP32S3
      h.board = 1;
#else
      h.board = 0;
#endif
      h.fw = VTAP_FW_VERSION;
      emit_hello(rw, h);
      first_hello = false;
      next_hello = now + HELLO_US;
    }

    if (capture_ready) {
      if (!builders_tuned) {
        // The capture clock rate is known only once the capture timer exists.
        edges_b[0].set_ticks_per_us(tick_hz / 1000000u);
        edges_b[1].set_ticks_per_us(tick_hz / 1000000u);
        builders_tuned = true;
      }
      // Bytes first: they are the record that must not be lost.
      ByteItem bi;
      while (byte_ring.pop(bi)) {
        WireState *w = &wires[bi.wire & 1];
        const uint64_t t = unwrap32(now, bi.t_lo);
        bytes_b[bi.wire & 1].add(t, bi.value, bi.flags);
        w->sent_bytes++;
        follow_by_errors(w, t, bi.value, bi.flags);
      }

      EdgeItem ei;
      int budget = EDGE_ITEMS_PER_PASS;
      while (budget-- > 0 && edge_ring.pop(ei)) {
        const uint8_t wire = (ei.meta >> 1) & 1u;
        edges_b[wire].add(unwrap30(now, ei.meta >> 2), ei.cap, ei.meta & 1u);
        wires[wire].sent_edges++;
      }
      // Bytes before edges here too, so a byte record is never stuck behind edge records.
      for (int i = 0; i < 2; i++) {
        if (!bytes_b[i].open()) {
          bytes_since[i] = 0;
        } else if (bytes_since[i] == 0) {
          bytes_since[i] = now;
        } else if (now - bytes_since[i] >= RECORD_MAX_AGE_US) {
          bytes_b[i].flush();
          bytes_since[i] = 0;
        }
      }
      for (int i = 0; i < 2; i++) {
        if (!edges_b[i].open()) {
          edges_since[i] = 0;
        } else if (edges_since[i] == 0) {
          edges_since[i] = now;
        } else if (now - edges_since[i] >= RECORD_MAX_AGE_US) {
          edges_b[i].flush();
          edges_since[i] = 0;
        }
      }

      for (int i = 0; i < 2; i++) {
        WireState *w = &wires[i];
        if (w->eb_open && now - w->eb_last_t > 20000)
          errors_close_burst(w);
        follow_by_edges(w, now_lo);
#ifdef VTAP_EDGES
        storm_service(w, now_lo);
#endif
        if (w->fifo_ovf != w->reported_ovf) {
          w->reported_ovf = w->fifo_ovf;
          post_event(EV_FIFO_OVERFLOW, w->index, w->reported_ovf, 0, 0);
        }
      }
      const uint32_t bd = byte_ring.drops();
      if (bd != reported_byte_drops) {
        post_event(EV_BYTE_RING_DROP, 0xFF, bd - reported_byte_drops, bd, 0);
        reported_byte_drops = bd;
      }
      const uint32_t ed = edge_ring.drops();
      if (ed != reported_edge_drops) {
        post_event(EV_EDGE_RING_DROP, 0xFF, ed - reported_edge_drops, ed, 0);
        reported_edge_drops = ed;
      }
    }

    QueuedEvent ev;
    while (xQueueReceive(event_queue, &ev, 0) == pdTRUE)
      emit_event(rw, ev.t_us, ev.code, ev.wire, ev.a, ev.b, ev.c);

    if (now >= next_heartbeat) {
      // Send what the builders hold first. The heartbeat's "sent" counts then cover exactly
      // the records that are ahead of it in the stream, which is what the Mac checks.
      for (int i = 0; i < 2; i++) {
        bytes_b[i].flush();
        bytes_since[i] = 0;
      }
      for (int i = 0; i < 2; i++) {
        edges_b[i].flush();
        edges_since[i] = 0;
      }
      HeartbeatInfo hb{};
      hb.t_us = now;
      hb.records_sent = rw.records();
      hb.out_bytes = rw.bytes();
      hb.byte_ring_drops = byte_ring.drops();
      hb.edge_ring_drops = edge_ring.drops();
      hb.byte_ring_high = static_cast<uint16_t>(byte_ring.high_water());
      hb.edge_ring_high = static_cast<uint16_t>(edge_ring.high_water());
      hb.out_stall_ms = out_stall_us / 1000u;
      hb.free_heap_min = static_cast<uint32_t>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
      fill_wire_stats(hb.wire[0], &wires[0], now_lo);
      fill_wire_stats(hb.wire[1], &wires[1], now_lo);
      emit_heartbeat(rw, hb);
      next_heartbeat = now + HEARTBEAT_US;
    }

    vTaskDelay(1);
  }
}

// ---- capture start-up (runs once, on core 0) ------------------------------------------------

// Interrupts belong to the core that allocates them, so this short task exists only to make
// the allocations happen on core 0.
static void capture_init_task(void *arg) {
  for (int i = 0; i < 2; i++) {
    gpio_config_t io{};
    io.pin_bit_mask = 1ULL << wires[i].pin;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&io);
  }
#ifdef VTAP_EDGES
  // Edge capture first: it selects the pad as a plain GPIO input, and the UART then adds
  // its own receive signal to the same pad.
  esp_err_t err = edge_path_start();
  if (err != ESP_OK)
    post_event(EV_SETUP_ERROR, 0xFF, 1, static_cast<uint32_t>(err), 0);
#endif
  for (int i = 0; i < 2; i++) {
    esp_err_t uerr = uart_path_start(&wires[i], wires[i].baud);
    if (uerr != ESP_OK)
      post_event(EV_SETUP_ERROR, static_cast<uint8_t>(i), 2, static_cast<uint32_t>(uerr), 0);
  }
  capture_ready = true;
  vTaskDelete(nullptr);
}

// ---- loopback test transmitter (test builds only) -------------------------------------------

#ifdef VTAP_LOOPBACK
static portMUX_TYPE loop_mux = portMUX_INITIALIZER_UNLOCKED;

// Sends one byte on one or both test pins: start bit, eight data bits low bit first, stop
// bit. Interrupts on this core are held off for the one byte so the bit times are exact;
// the capture interrupts live on the other core and are not affected.
static void loop_send_byte(int pin_a, int pin_b, uint8_t val_a, uint8_t val_b, uint32_t cycles_per_bit) {
  const uint32_t frame_a = (static_cast<uint32_t>(val_a) << 1) | 0x200u;
  const uint32_t frame_b = (static_cast<uint32_t>(val_b) << 1) | 0x200u;
  portENTER_CRITICAL(&loop_mux);
  const uint32_t t0 = esp_cpu_get_cycle_count();
  for (uint32_t bit = 0; bit < 10; bit++) {
    if (pin_a >= 0)
      gpio_set_level(static_cast<gpio_num_t>(pin_a), (frame_a >> bit) & 1u);
    if (pin_b >= 0)
      gpio_set_level(static_cast<gpio_num_t>(pin_b), (frame_b >> bit) & 1u);
    const uint32_t target = (bit + 1) * cycles_per_bit;
    while (static_cast<uint32_t>(esp_cpu_get_cycle_count() - t0) < target) {
    }
  }
  portEXIT_CRITICAL(&loop_mux);
}

static void loopback_task(void *arg) {
  for (int i = 0; i < 2; i++) {
    gpio_config_t io{};
    io.pin_bit_mask = 1ULL << test_pins[i];
    io.mode = GPIO_MODE_OUTPUT;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    gpio_set_level(static_cast<gpio_num_t>(test_pins[i]), 1);  // a serial line rests high
    gpio_config(&io);
    gpio_set_level(static_cast<gpio_num_t>(test_pins[i]), 1);
  }
  const uint32_t cpu_hz = static_cast<uint32_t>(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ) * 1000000u;
  vTaskDelay(pdMS_TO_TICKS(3000));
  uint32_t cycle = 0;
  for (;;) {
    post_event(EV_LOOP_CYCLE, 0xFF, cycle, VTAP_LOOP_SCRIPT_ID, VTAP_LOOP_STEP_COUNT);
    vTaskDelay(pdMS_TO_TICKS(VTAP_LOOP_LEAD_MS));
    for (uint32_t s = 0; s < VTAP_LOOP_STEP_COUNT; s++) {
      const LoopStep &st = VTAP_LOOP_STEPS[s];
      const uint32_t cycles_per_bit = cpu_hz / st.baud;
      const int pin_a = (st.wire == 0 || st.wire == 2) ? test_pins[0] : -1;
      const int pin_b = (st.wire == 1 || st.wire == 2) ? test_pins[1] : -1;
      post_event(EV_LOOP_STEP, st.wire, s, cycle, st.baud);
      for (uint32_t k = 0; k < st.len; k++) {
        const uint8_t a = VTAP_LOOP_DATA[st.offset_a + k];
        const uint8_t b = VTAP_LOOP_DATA[st.offset_b + k];
        loop_send_byte(pin_a, pin_b, a, b, cycles_per_bit);
      }
      vTaskDelay(pdMS_TO_TICKS(st.gap_ms));
    }
    cycle++;
    vTaskDelay(pdMS_TO_TICKS(VTAP_LOOP_PAUSE_MS));
  }
}
#endif  // VTAP_LOOPBACK

// ---- component --------------------------------------------------------------------------------

void VtapComponent::setup() {
  out_baud = this->output_baud_;
  for (uint8_t i = 0; i < 2; i++) {
    wires[i].index = i;
    wires[i].pin = this->tap_pin_[i];
    wires[i].uart_num = (i == 0) ? UART_NUM_1 : UART_NUM_2;
    wires[i].baud = this->initial_baud_;
    test_pins[i] = this->test_pin_[i];
  }
  // The rings come from the heap. If the full size cannot be had in one piece, take half,
  // and so on: a smaller ring still works, and its size is reported in the hello record.
  uint32_t byte_items = BYTE_RING_ITEMS;
  uint32_t edge_items = EDGE_RING_ITEMS;
  ByteItem *byte_store = nullptr;
  EdgeItem *edge_store = nullptr;
  while (byte_store == nullptr && byte_items >= 256) {
    byte_store = static_cast<ByteItem *>(heap_caps_malloc(byte_items * sizeof(ByteItem), MALLOC_CAP_INTERNAL));
    if (byte_store == nullptr)
      byte_items /= 2;
  }
  while (edge_store == nullptr && edge_items >= 256) {
    edge_store = static_cast<EdgeItem *>(heap_caps_malloc(edge_items * sizeof(EdgeItem), MALLOC_CAP_INTERNAL));
    if (edge_store == nullptr)
      edge_items /= 2;
  }
  event_queue = xQueueCreate(32, sizeof(QueuedEvent));
  if (byte_store == nullptr || edge_store == nullptr || event_queue == nullptr) {
    this->mark_failed();
    return;
  }
  byte_ring.init(byte_store, byte_items);
  edge_ring.init(edge_store, edge_items);

  xTaskCreatePinnedToCore(writer_task, "vtap_out", 6144, nullptr, WRITER_PRIORITY, nullptr, 1);
  xTaskCreatePinnedToCore(capture_init_task, "vtap_init", 8192, nullptr, 5, nullptr, 0);
#ifdef VTAP_LOOPBACK
  xTaskCreatePinnedToCore(loopback_task, "vtap_loop", 4096, nullptr, LOOPBACK_PRIORITY, nullptr, 1);
#endif
}

}  // namespace vtap
}  // namespace esphome

#endif  // USE_ESP32
