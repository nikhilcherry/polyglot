#if defined(POLYGLOT_IR_BRIDGE) && defined(ARDUINO) && defined(POLYGLOT_AC_REMOTE)
#include "app/finale_ir_bridge.h"

#include <Arduino.h>
#include <IRrecv.h>
#include <IRremoteESP8266.h>
#include <IRsend.h>
#include <IRutils.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <driver/rmt.h>

#include "app/finale_ir_probe.h"
#include "polyglot/capture_gpio.h"

// IRremoteESP8266 keeps its capture state in this global. We never call enableIRIn(), so no
// interrupt or timer of the library runs: we fill the buffer from Polyglot's capture and ask the
// library to decode it.
namespace _IRrecv { extern volatile irparams_t params; }

namespace finale::ir_bridge {
namespace {
constexpr uint16_t BUFFER = polyglot::MAX_TIMINGS + 2;  // gap + timings + decode()'s terminator
IRrecv* decoder = nullptr;
std::atomic<uint32_t> lastEmission{0};
std::atomic<bool> everEmitted{false};

uint32_t presses = 0;
bool haveLast = false;
char lastLine[SPEC_MAX + 8]{};

constexpr uint16_t RAW_MIN = 12;       // shorter bursts are receiver noise, not a remote
constexpr size_t RAW_PER_LINE = 24;
uint16_t lastRaw[polyglot::MAX_TIMINGS]{};
uint16_t lastRawCount = 0;
uint16_t txRaw[polyglot::MAX_TIMINGS]{};
uint16_t txRawCount = 0;

char pending[SPEC_MAX]{};
volatile bool havePending = false;
uint32_t replays = 0;

bool muted(uint32_t now) {
  return everEmitted.load() && now - lastEmission.load() < SELF_MUTE_MS;
}

struct Spec {
  decode_type_t type = UNKNOWN;
  char proto[24]{};
  char hex[140]{};
  unsigned bits = 0;
  const char* digits = nullptr;
};

const char* parse(const char* text, Spec& s) {
  if (std::sscanf(text, "%23s %139s %u", s.proto, s.hex, &s.bits) != 3 || !s.bits)
    return "usage: <PROTOCOL> <0xHEX> <bits>";
  s.type = strToDecodeType(s.proto);
  if (s.type == UNKNOWN || s.type == UNUSED || !IRsend::defaultBits(s.type)) return "unknown protocol";
  s.digits = s.hex;
  if (s.digits[0] == '0' && (s.digits[1] == 'x' || s.digits[1] == 'X')) s.digits += 2;
  const size_t n = std::strlen(s.digits);
  if (!n || n > 128) return "bad hex";
  for (size_t i = 0; i < n; ++i)
    if (!isxdigit(static_cast<unsigned char>(s.digits[i]))) return "bad hex";
  if (!hasACState(s.type) && n > 16) return "bad hex";
  return nullptr;
}
}  // namespace

void begin() {
  // Pin argument is only stored; enableIRIn() is never called.
  if (!decoder) {
    decoder = new IRrecv(polyglot::IR_RECEIVE_PIN, BUFFER, 50, false);
    decoder->setUnknownThreshold(kUnknownThreshold);  // keeps decodeHash as the catch-all
  }
}

void noteOwnEmission() {
  lastEmission.store(millis());
  everEmitted.store(true);
}

void observe(const polyglot::Capture& c) {
  // decodeHash needs >= kUnknownThreshold entries; that also guarantees decode() never calls
  // resume(), which would touch the library's (unused) hardware timer.
  if (!decoder || c.overflow || c.captureLoss || c.count + 1u < kUnknownThreshold + 2u ||
      c.count + 2u > BUFFER || muted(millis()))
    return;
  volatile irparams_t& p = _IRrecv::params;
  p.rawbuf[0] = 0xFFFF;  // leading gap
  for (uint16_t i = 0; i < c.count; ++i) {
    const uint32_t ticks = (c.timings[i] + kRawTick / 2) / kRawTick;
    p.rawbuf[i + 1] = ticks > 0xFFFF ? 0xFFFF : static_cast<uint16_t>(ticks);
  }
  p.rawlen = c.count + 1;
  p.overflow = false;
  p.rcvstate = kStopState;
  decode_results r;
  const bool ok = decoder->decode(&r);
  p.rcvstate = kIdleState;
  if (!ok || r.repeat || r.decode_type == UNUSED) return;
  if (r.decode_type == UNKNOWN) {
    // Any remote the library can't name: keep the timings so it can still be learned and replayed.
    if (c.count < RAW_MIN) return;
    for (uint16_t i = 0; i < c.count; ++i) lastRaw[i] = c.timings[i] > 0xFFFF ? 0xFFFF : c.timings[i];
    lastRawCount = c.count;
    ++presses;
    haveLast = true;
    std::snprintf(lastLine, sizeof(lastLine), "UNKNOWN 0x%08llX %u", (unsigned long long)r.value, c.count);
    return;
  }
  ++presses;
  haveLast = true;
  std::snprintf(lastLine, sizeof(lastLine), "%s %s %u", typeToString(r.decode_type).c_str(),
                resultToHexidecimal(&r).c_str(), r.bits);
}

void formatLast(char* out, size_t capacity) {
  if (haveLast) std::snprintf(out, capacity, "IRRX %lu %s", (unsigned long)presses, lastLine);
  else std::snprintf(out, capacity, "IRRX %lu NONE", (unsigned long)presses);
}

const char* check(const char* spec) {
  Spec s;
  return parse(spec, s);
}

bool transmit(const char* text, int pin, char* reply, size_t capacity) {
  Spec s;
  if (const char* error = parse(text, s)) {
    std::snprintf(reply, capacity, "IRTX ERROR %s", error);
    return false;
  }
  if (polyglot::ir_probe::reserveTransmitter() != polyglot::ir_probe::Admission::Reserved) {
    std::snprintf(reply, capacity, "IRTX BUSY %s %s %u", s.proto, s.hex, s.bits);
    return false;
  }
  noteOwnEmission();
  // Borrow the LED pin from the RMT channel (pinMode routes it back to plain GPIO).
  IRsend sender(static_cast<uint16_t>(pin));
  sender.begin();
  bool ok;
  if (hasACState(s.type)) {
    uint8_t state[64]{};
    const size_t digits = std::strlen(s.digits), bytes = (digits + 1) / 2;
    for (size_t i = 0; i < bytes; ++i) {
      const char pair[3] = {s.digits[2 * i], 2 * i + 1 < digits ? s.digits[2 * i + 1] : '0', 0};
      state[i] = static_cast<uint8_t>(std::strtoul(pair, nullptr, 16));
    }
    ok = sender.send(s.type, state, bytes);
  } else {
    ok = sender.send(s.type, std::strtoull(s.digits, nullptr, 16), s.bits);
  }
  digitalWrite(pin, LOW);
  // Give the pin back to the AC sender's RMT channel.
  rmt_set_gpio(polyglot::ir_probe::CHANNEL, RMT_MODE_TX, static_cast<gpio_num_t>(pin), false);
  noteOwnEmission();
  polyglot::ir_probe::releaseTransmitter();
  std::snprintf(reply, capacity, "IRTX %s %s %s %u", ok ? "OK" : "FAILED", s.proto, s.hex, s.bits);
  return ok;
}

void queueRemote(const char* spec, size_t length) {
  if (havePending || length >= sizeof(pending)) return;
  std::memcpy(pending, spec, length);
  pending[length] = 0;
  havePending = true;
}

void poll(int pin) {
  if (!havePending) return;
  char reply[SPEC_MAX + 32];
  if (transmit(pending, pin, reply, sizeof(reply)) || std::strncmp(reply, "IRTX BUSY", 9)) {
    havePending = false;  // sent, or not sendable: drop it
    if (!std::strncmp(reply, "IRTX OK", 7)) ++replays;
  }
  // BUSY: the AC repeat holds the LED; try again on the next loop.
}

uint32_t replayed() { return replays; }

void formatRaw(uint32_t offset, char* out, size_t capacity) {
  int used = std::snprintf(out, capacity, "IRRAW %lu %u %lu ", (unsigned long)presses, lastRawCount,
                           (unsigned long)offset);
  for (size_t i = offset, k = 0; i < lastRawCount && k < RAW_PER_LINE && used > 0 && (size_t)used < capacity; ++i, ++k)
    used += std::snprintf(out + used, capacity - used, k ? ",%u" : "%u", lastRaw[i]);
}

const char* fillRaw(const char* args, char* out, size_t capacity) {
  char* p = nullptr;
  const unsigned long offset = std::strtoul(args, &p, 10);
  if (p == args || offset > txRawCount || *p != ' ') return "IRBUF ERROR usage: IRBUF <offset> t,t,t";
  size_t at = offset;
  for (++p; *p;) {
    char* end = nullptr;
    const unsigned long v = std::strtoul(p, &end, 10);
    if (end == p || !v || v > 0xFFFF || at >= polyglot::MAX_TIMINGS) return "IRBUF ERROR bad value or too long";
    txRaw[at++] = static_cast<uint16_t>(v);
    p = *end == ',' ? end + 1 : end;
    if (*end && *end != ',') return "IRBUF ERROR bad separator";
  }
  txRawCount = at;
  std::snprintf(out, capacity, "IRBUF OK %u", txRawCount);
  return nullptr;
}

bool transmitRaw(const char* args, int pin, char* reply, size_t capacity) {
  unsigned count = 0, khz = 0;
  if (std::sscanf(args, "%u %u", &count, &khz) != 2 || !count || count != txRawCount || khz < 20 || khz > 60) {
    std::snprintf(reply, capacity, "IRTX ERROR usage: IR SENDRAW <count = %u loaded> <kHz 20-60>", txRawCount);
    return false;
  }
  if (polyglot::ir_probe::reserveTransmitter() != polyglot::ir_probe::Admission::Reserved) {
    std::snprintf(reply, capacity, "IRTX BUSY RAW %u %u", count, khz);
    return false;
  }
  noteOwnEmission();
  IRsend sender(static_cast<uint16_t>(pin));
  sender.begin();
  sender.sendRaw(txRaw, count, khz);
  digitalWrite(pin, LOW);
  rmt_set_gpio(polyglot::ir_probe::CHANNEL, RMT_MODE_TX, static_cast<gpio_num_t>(pin), false);
  noteOwnEmission();
  polyglot::ir_probe::releaseTransmitter();
  std::snprintf(reply, capacity, "IRTX OK RAW %u %u", count, khz);
  return true;
}
}  // namespace finale::ir_bridge
#endif
