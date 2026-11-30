// Link-only preflight for the libraries used in the finale firmware.
// This file is deliberately inert on a board. Do not upload the probe.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <IRrecv.h>
#include <WiFi.h>

namespace {
volatile bool exerciseLibraries = false;
}

void polyglotCheckLibraries() {
  if (!exerciseLibraries) return;
  IRrecv receiver(4, 1024, 50, true);
  JsonDocument message;
  message["pin"] = 4;
  decode_results result{};
  (void)receiver.decode(&result);
  (void)WiFi.status();
}
