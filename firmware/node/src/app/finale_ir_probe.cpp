#ifdef POLYGLOT_B_IR_PIN
#include "app/finale_ac_sender.h"
#include "app/finale_ir_probe.h"

#include <Arduino.h>
#include <atomic>
#include <cstring>

namespace polyglot::ir_probe {
namespace {
static_assert(POLYGLOT_B_IR_PIN == 5 || POLYGLOT_B_IR_PIN == 21, "Unsupported Node B IR wiring");
constexpr int TX_BUFFER_SIZE = 512;
rmt_item32_t bursts[12]{};
bool ready = false;
std::atomic_flag reserved = ATOMIC_FLAG_INIT;

bool command(const char* line, size_t length) {
  if (length == 6 && std::memcmp(line, "STATUS", 6) == 0) {
    return true;
  } else if (length == 5 && std::memcmp(line, "PROBE", 5) == 0) {
    switch (reserveTransmitter()) {
      case Admission::Unavailable: Serial.println("ERR IR init"); break;
      case Admission::Busy: Serial.println("BUSY"); break;
      case Admission::Reserved: {
        const auto rc = rmt_write_items(CHANNEL, bursts, 12, false);
        releaseTransmitter();
        Serial.println(rc == ESP_OK ? "QUEUED" : "ERR IR write");
        break;
      }
    }
  } else {
    Serial.println("ERR expected STATUS or PROBE");
  }
  return false;
}
}  // namespace

Admission reserveTransmitter() {
  if (!ready) return Admission::Unavailable;
  if (reserved.test_and_set()) return Admission::Busy;
  if (rmt_wait_tx_done(CHANNEL, 0) == ESP_OK) return Admission::Reserved;
  releaseTransmitter();
  return Admission::Busy;
}

void releaseTransmitter() { reserved.clear(); }
bool isReady() { return ready; }

static void beginEmitter(int pin) {
  rmt_config_t config{};
  config.rmt_mode = RMT_MODE_TX;
  config.channel = CHANNEL;
  config.gpio_num = static_cast<gpio_num_t>(pin);
  config.clk_div = 80;
  config.mem_block_num = 1;
  config.tx_config.carrier_en = true;
  config.tx_config.carrier_freq_hz = 38000;
  config.tx_config.carrier_duty_percent = 33;
  config.tx_config.carrier_level = RMT_CARRIER_LEVEL_HIGH;
  config.tx_config.idle_output_en = true;
  config.tx_config.idle_level = RMT_IDLE_LEVEL_LOW;
  // At 1 us per tick the receiver should see 12 marks and 11 alternating gaps.
  for (size_t i = 0; i < 12; ++i) {
    bursts[i].level0 = 1;
    bursts[i].duration0 = 600;
    bursts[i].level1 = 0;
    bursts[i].duration1 = i % 2 == 0 ? 900 : 1500;
  }
  ready = rmt_config(&config) == ESP_OK && rmt_driver_install(CHANNEL, 0, 0) == ESP_OK;
#ifdef POLYGLOT_AC_REMOTE
  ac_sender::begin();
#endif
}

void begin() {
  Serial.setTxBufferSize(TX_BUFFER_SIZE);
  Serial.begin(115200);
  Serial.setDebugOutput(false);
  beginEmitter(POLYGLOT_B_IR_PIN);
}

#ifdef POLYGLOT_A_IR_PIN
void beginNodeA() {
  static_assert(POLYGLOT_A_IR_PIN == 5 || POLYGLOT_A_IR_PIN == 19, "Node A emitter is wired to GPIO5 (GPIO19 on the rewired board)");
  digitalWrite(POLYGLOT_A_IR_PIN, LOW);
  pinMode(POLYGLOT_A_IR_PIN, OUTPUT);
  beginEmitter(POLYGLOT_A_IR_PIN);
}
#endif

bool poll() {
  static char line[12];
  static size_t used = 0;
  // B is the only writer. Leave room for the entire reply before admitting
  // a command. Half the buffer also exceeds the S3's FIFO-only credit,
  // which availableForWrite() can report when the TX ring is full.
  if (!Serial.available() || Serial.availableForWrite() < TX_BUFFER_SIZE / 2) return false;
  for (unsigned i = 0; i < 32 && Serial.available(); ++i) {
    const int ch = Serial.read();
    if (ch < 0) break;
    if (ch == '\n') {
      size_t length = used;
      used = 0;
      if (length >= sizeof(line)) return false;
      if (length && line[length - 1] == '\r') --length;
      return length && command(line, length);  // one command per radio-loop turn
    } else if (used < sizeof(line)) {
      line[used++] = static_cast<char>(ch);
    }
  }
  return false;
}

void writeStatus(const char* nodeReadiness) {
  Serial.printf("B IR GPIO%d %s | %s\n", POLYGLOT_B_IR_PIN, ready ? "READY" : "FAULT", nodeReadiness);
}
}  // namespace polyglot::ir_probe
#endif
