#pragma once
#include <cstdint>
#define IRAM_ATTR
constexpr int LOW = 0;
inline uint32_t testMillis = 0;
inline uint32_t millis() { return testMillis; }
inline uint32_t micros() { return testMillis * 1000; }
inline void delay(unsigned ms) { testMillis += ms; }
inline int digitalRead(int) { return LOW; }
