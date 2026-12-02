#if defined(ARDUINO)

#include "polyglot/capture_gpio.h"

#include <Arduino.h>
#include <driver/pcnt.h>
#include <esp_timer.h>
#include <soc/gpio_reg.h>
#include <soc/soc.h>

namespace polyglot {

namespace {

static_assert(IR_RECEIVE_PIN < 32, "the level is read from the low GPIO input register");
static_assert(HARDWARE_COUNT_MODULUS <= INT16_MAX, "PCNT counts in 16 signed bits");

static_assert(MAX_COUNTER_AUDIT_US * (2ULL * APB_CLK_FREQ) / 1000000 <
              uint64_t{HARDWARE_COUNT_MODULUS} * SECOND_COUNT_MODULUS,
              "independent edge counts can alias within the audit interval");

// 1024 edges is at least 250 ms of continuous signal at the fastest supported bit rate.
EdgeRing<1024> ring;

inline __attribute__((always_inline)) bool readLevel() {
  return ((REG_READ(GPIO_IN_REG) >> IR_RECEIVE_PIN) & 1u) != 0;
}

void IRAM_ATTR onEdgeInterrupt() {
  const uint64_t now = static_cast<uint64_t>(esp_timer_get_time());
  ring.push(now, readLevel());
}

bool configureCounter(pcnt_unit_t unit, int16_t modulus) {
  pcnt_config_t config = {};
  config.pulse_gpio_num = IR_RECEIVE_PIN;
  config.ctrl_gpio_num = PCNT_PIN_NOT_USED;
  config.lctrl_mode = PCNT_MODE_KEEP;
  config.hctrl_mode = PCNT_MODE_KEEP;
  config.pos_mode = PCNT_COUNT_INC;
  config.neg_mode = PCNT_COUNT_INC;
  // The counter returns to zero when it reaches this limit.
  config.counter_h_lim = modulus;
  config.counter_l_lim = -1;
  config.unit = unit;
  config.channel = PCNT_CHANNEL_0;
  // No glitch filter: an edge the interrupt could have seen must be counted here too.
  return pcnt_unit_config(&config) == ESP_OK && pcnt_filter_disable(unit) == ESP_OK &&
         pcnt_counter_pause(unit) == ESP_OK && pcnt_counter_clear(unit) == ESP_OK;
}

}  // namespace

uint64_t captureNowUs() { return static_cast<uint64_t>(esp_timer_get_time()); }

bool GpioEdgeSource::begin() {
  // pinMode() resets the pin, so it has to come before the counter is attached to it.
  pinMode(IR_RECEIVE_PIN, INPUT_PULLUP);
  hardwareCounter_ = configureCounter(PCNT_UNIT_0, HARDWARE_COUNT_MODULUS) &&
                     configureCounter(PCNT_UNIT_1, SECOND_COUNT_MODULUS);
  // An edge between these two calls makes the counts differ. The engine reports that as
  // one loss at boot, before any experiment can start.
  if (hardwareCounter_) {
    hardwareCounter_ = pcnt_counter_resume(PCNT_UNIT_0) == ESP_OK &&
                       pcnt_counter_resume(PCNT_UNIT_1) == ESP_OK;
  }
  attachInterrupt(digitalPinToInterrupt(IR_RECEIVE_PIN), onEdgeInterrupt, CHANGE);
  return hardwareCounter_;
}

bool GpioEdgeSource::pop(Edge& out) { return ring.pop(out); }
uint32_t GpioEdgeSource::dropped() { return ring.dropped(); }

EdgeStatus GpioEdgeSource::status() {
  EdgeStatus s;
  const uint32_t before = ring.seen();
  int16_t count = 0;
  int16_t second = 0;
  if (hardwareCounter_ && pcnt_get_counter_value(PCNT_UNIT_0, &count) == ESP_OK &&
      pcnt_get_counter_value(PCNT_UNIT_1, &second) == ESP_OK && count >= 0 && second >= 0) {
    s.hardwareValid = true;
    s.hardware = static_cast<uint32_t>(count);
    s.secondHardware = static_cast<uint32_t>(second);
  }
  s.lineHigh = readLevel();
  s.dropped = ring.dropped();
  s.seen = ring.seen();
  s.stable = s.seen == before && ring.empty();
  return s;
}

}  // namespace polyglot

#endif  // ARDUINO
