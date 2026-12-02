#if defined(POLYGLOT_AC_REMOTE) && defined(POLYGLOT_B_IR_PIN)
#include "app/finale_ac_sender.h"
#include "app/finale_ir_probe.h"

#include <atomic>
#include <nvs.h>
#if defined(POLYGLOT_AC_WIRED) && defined(ARDUINO)
#include <Arduino.h>
#include <driver/gpio.h>
#include <soc/io_mux_reg.h>
#include "hal/board.h"
#endif
#if defined(POLYGLOT_IR_BRIDGE) && defined(ARDUINO)
#include "app/finale_ir_bridge.h"
#define BRIDGE_NOTE_EMISSION() finale::ir_bridge::noteOwnEmission()
#else
#define BRIDGE_NOTE_EMISSION() ((void)0)
#endif

namespace polyglot::ac_sender {
namespace {
static_assert(POLYGLOT_B_IR_PIN == 21, "AC remote requires Node B GPIO21 wiring");
constexpr int MIN_TEMP = 17, MAX_TEMP = 30;
constexpr int DEFAULT_TEMP = 24;
// Original NVS values 17..30 mean cooling. A flagged record carries the last
// completed cooling setpoint in the same byte as the off or uncertain state.
constexpr uint8_t TEMP_MASK = 0x1F, OFF = 0x40, UNCERTAIN = 0x80;
constexpr uint32_t OFF_CODE = 0xB27BE0u;
constexpr uint8_t TEMPERATURE_CODE[] = {0, 1, 3, 2, 6, 7, 5, 4, 12, 13, 9, 8, 10, 11};
static_assert(sizeof(TEMPERATURE_CODE) == MAX_TEMP - MIN_TEMP + 1);
constexpr size_t FRAME_ITEMS = 1 + 48 + 1;  // header, normal/inverse data, footer
rmt_item32_t waveform[2 * FRAME_ITEMS + 2]{};  // must outlive an uncertain RMT completion
nvs_handle_t store;
bool storeReady = false;
std::atomic<uint8_t> last{0};

bool valid(int temp) { return temp >= MIN_TEMP && temp <= MAX_TEMP; }

bool validRecord(uint8_t value) {
  if (!value || valid(value)) return true;
  const int flag = value & ~TEMP_MASK;
  const int temp = value & TEMP_MASK;
  return (flag == OFF || flag == UNCERTAIN) && (!temp || valid(temp));
}

void encode(uint32_t state) {
  // Transmit each byte MSB first, then its inverse.
  size_t i = 0;
  auto item = [&](bool level, uint16_t first, uint16_t space) {
    waveform[i].level0 = level;
    waveform[i].duration0 = first;
    waveform[i].level1 = 0;
    waveform[i++].duration1 = space;
  };
  // Fitted to 7 complete captures of a working sender on 2026-12-01. The real AC
  // responded to these timings. Periods (8840, 1080, 2150 us) match the recording;
  // the mark/space split is estimated. One repeat, as in IRremoteESP8266.
  for (unsigned frame = 0; frame < 2; ++frame) {
    item(true, 4500, 4340);
    for (int shift = 16; shift >= 0; shift -= 8) {
      const unsigned byte = (state >> shift) & 0xFF;
      const unsigned pair = (byte << 8) | (byte ^ 0xFF);
      for (int bit = 15; bit >= 0; --bit) item(true, 540, pair & (1u << bit) ? 1610 : 540);
    }
    item(true, 540, 5150);
  }
  // Final 100 ms idle. Each RMT half-item supports at most 32767 ticks.
  item(false, 25000, 25000);
  item(false, 25000, 25000);
}

void encodeCooling(int temperature) {
  encode(0xB2BF00u | (uint32_t{TEMPERATURE_CODE[temperature - MIN_TEMP]} << 4));
}

#if defined(POLYGLOT_AC_WIRED) && defined(ARDUINO)
std::atomic<uint32_t> padHigh{0}, padSamples{0};

// Read the emitter pin itself during the 4.5 ms header mark. A working 38 kHz,
// 33% carrier reads high in roughly a third of samples. This checks the pin, not the LED.
void samplePad() {
  const int pin = drivelink::hal::readIdentity().role == 'B' ? POLYGLOT_B_IR_PIN : POLYGLOT_A_IR_PIN;
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[pin]);  // leaves the RMT output routing alone
  uint32_t high = 0, total = 0;
  delayMicroseconds(300);
  for (const uint32_t start = micros(); micros() - start < 3000; ++total)
    high += gpio_get_level(static_cast<gpio_num_t>(pin));
  padHigh.store(high);
  padSamples.store(total);
}

bool transmitEncoded() {
  BRIDGE_NOTE_EMISSION();
  drivelink::hal::setLed(true);  // visible: the firmware is sending; not proof of IR light
  const bool queued = rmt_write_items(ir_probe::CHANNEL, waveform, sizeof(waveform) / sizeof(waveform[0]), false) == ESP_OK;
  if (queued) samplePad();
  const bool done = queued && rmt_wait_tx_done(ir_probe::CHANNEL, pdMS_TO_TICKS(400)) == ESP_OK;
  drivelink::hal::setLed(false);
  BRIDGE_NOTE_EMISSION();
  return done;
}
#else
bool transmitEncoded() {
  BRIDGE_NOTE_EMISSION();
  return rmt_write_items(ir_probe::CHANNEL, waveform, sizeof(waveform) / sizeof(waveform[0]), false) == ESP_OK &&
         rmt_wait_tx_done(ir_probe::CHANNEL, pdMS_TO_TICKS(400)) == ESP_OK;
}
#endif

bool persist(uint8_t value) {
  uint8_t verified = 0;
  return nvs_set_u8(store, "last", value) == ESP_OK && nvs_commit(store) == ESP_OK &&
         nvs_get_u8(store, "last", &verified) == ESP_OK && verified == value;
}

Result sendReserved(Command command, int value) {
  if (!storeReady) return Result::StorageError;
  if (command != Command::Set && value != 0) return Result::OutOfRange;
  const uint8_t previous = last.load();
  const uint8_t lastCooling = previous & TEMP_MASK;
  int target;
  switch (command) {
    case Command::Set: target = value; break;
    case Command::On: target = lastCooling ? lastCooling : DEFAULT_TEMP; break;
    case Command::Off: target = OFF | lastCooling; break;
    case Command::Increase:
    case Command::Decrease:
      if (!valid(previous)) return Result::NeedSetpoint;
      target = previous + (command == Command::Increase ? 1 : -1);
      break;
    default: return Result::OutOfRange;
  }
  if (command == Command::Off) {
    encode(OFF_CODE);
  } else {
    if (!valid(target)) return Result::OutOfRange;
    encodeCooling(target);
  }

  // A cut after this sentinel cannot restore a stale base for relative
  // commands. An explicit ON can still recover the last completed cooling temp.
  const uint8_t pending = UNCERTAIN | lastCooling;
  last.store(pending);
  if (!persist(pending)) return Result::StorageError;
  if (!transmitEncoded())
    return Result::Uncertain;
  if (!persist(static_cast<uint8_t>(target))) return Result::Uncertain;
  last.store(static_cast<uint8_t>(target));
  return Result::Emitted;
}
}  // namespace

void begin() {
  if (storeReady) return;
  if (nvs_open("pg_ac_remote", NVS_READWRITE, &store) != ESP_OK) return;
  uint8_t value = 0;
  const auto read = nvs_get_u8(store, "last", &value);
  if (read == ESP_OK || read == ESP_ERR_NVS_NOT_FOUND) {
    last.store(validRecord(value) ? value : 0);
    storeReady = true;
  } else {
    nvs_close(store);
  }
}

#ifdef POLYGLOT_A_IR_PIN
bool repeatArmed() {
  uint8_t enabled = 0;
  return storeReady && nvs_get_u8(store, "a_repeat", &enabled) == ESP_OK && enabled == 1;
}

bool setRepeatArmed(bool enabled) {
  uint8_t verified = 0;
  const uint8_t requested = enabled ? 1 : 0;
  return storeReady && nvs_set_u8(store, "a_repeat", requested) == ESP_OK &&
         nvs_commit(store) == ESP_OK && nvs_get_u8(store, "a_repeat", &verified) == ESP_OK &&
         verified == requested;
}

Result sendRepeat(int temperature) {
  if (temperature != 0 && !valid(temperature)) return Result::OutOfRange;
  switch (ir_probe::reserveTransmitter()) {
    case ir_probe::Admission::Unavailable: return Result::Unavailable;
    case ir_probe::Admission::Busy: return Result::Busy;
    case ir_probe::Admission::Reserved: break;
  }
  // Repeated identical frames on A need no per-transmission flash write.
  if (temperature == 0) encode(OFF_CODE);
  else encodeCooling(temperature);
  const bool completed = transmitEncoded();
  ir_probe::releaseTransmitter();
  return completed ? Result::Emitted : Result::Uncertain;
}
#endif

#if defined(POLYGLOT_AC_WIRED) && defined(ARDUINO)
void padCheck(uint32_t& high, uint32_t& samples) { high = padHigh.load(); samples = padSamples.load(); }

uint16_t loadAuto() {
  uint16_t value = NO_AUTO;
  return storeReady && nvs_get_u16(store, "auto", &value) == ESP_OK ? value : NO_AUTO;
}

bool saveAuto(uint16_t value) {
  uint16_t verified = 0;
  return storeReady && nvs_set_u16(store, "auto", value) == ESP_OK && nvs_commit(store) == ESP_OK &&
         nvs_get_u16(store, "auto", &verified) == ESP_OK && verified == value;
}
#endif

int lastSetpoint() {
  const uint8_t value = last.load();
  if (value & OFF) return -1;
  return valid(value) ? value : 0;
}

Result send(Command command, int value) {
  switch (ir_probe::reserveTransmitter()) {
    case ir_probe::Admission::Unavailable: return Result::Unavailable;
    case ir_probe::Admission::Busy: return Result::Busy;
    case ir_probe::Admission::Reserved: break;
  }
  const auto result = sendReserved(command, value);
  ir_probe::releaseTransmitter();
  return result;
}
}  // namespace polyglot::ac_sender
#endif
