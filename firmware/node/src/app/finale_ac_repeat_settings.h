// Runtime settings for B's repeat request and A's infrared timer.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace finale {
struct AcRepeatSettings {
  static constexpr int off = 0;  // wire value for the AC power-off frame
  int temperature = 24;       // 17..30 to cool, or off
  uint32_t irIntervalMs = 1000, radioIntervalMs = 10000;
  static constexpr uint32_t maxInterval = 2147483647;
  static constexpr size_t wireCapacity = 32;  // COOL 30 2147483647 2147483647 + NUL

  bool valid() const {
    return (temperature == off || (temperature >= 17 && temperature <= 30)) && irIntervalMs && radioIntervalMs &&
           irIntervalMs <= maxInterval && radioIntervalMs <= maxInterval;
  }
  bool operator==(const AcRepeatSettings& other) const {
    return temperature == other.temperature && irIntervalMs == other.irIntervalMs &&
           radioIntervalMs == other.radioIntervalMs;
  }
  void format(char (&out)[wireCapacity]) const {
    std::snprintf(out, sizeof(out), "COOL %d %lu %lu", temperature,
                  static_cast<unsigned long>(irIntervalMs), static_cast<unsigned long>(radioIntervalMs));
  }
  static bool parse(const char* text, AcRepeatSettings& result) {
    if (!std::strcmp(text, "COOL 24")) { result = {}; return true; }  // Original B firmware.
    if (std::strncmp(text, "COOL ", 5)) return false;
    const char* p = text + 5;
    uint32_t values[3]{};
    for (unsigned i = 0; i < 3; ++i) {
      if (i && *p++ != ' ') return false;
      if (*p < '0' || *p > '9') return false;
      do {
        const unsigned digit = *p++ - '0';
        if (values[i] > (maxInterval - digit) / 10) return false;
        values[i] = values[i] * 10 + digit;
      } while (*p >= '0' && *p <= '9');
    }
    const AcRepeatSettings settings{static_cast<int>(values[0]), values[1], values[2]};
    if (*p || !settings.valid()) return false;
    result = settings;
    return true;
  }
};
}
