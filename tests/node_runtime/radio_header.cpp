#include <Arduino.h>
#include <RadioLib.h>
#include <cassert>
#include <initializer_list>
#include "transport/lora_transport.h"

using namespace drivelink::transport;
int main() {
  for (uint32_t start : {0u, 100u, 101u, UINT32_MAX - 1, UINT32_MAX}) {
    LoraTransport transport;
    testMillis = start;
    assert(transport.begin() == Status::Ok);
    SX1262::scans = 0;
    SX1262::irq = RADIOLIB_SX126X_IRQ_HEADER_VALID | RADIOLIB_SX126X_IRQ_PREAMBLE_DETECTED;
    for (uint32_t age : {0u, 1u, 149u}) {
      testMillis = start + age;
      RxFrame frame;
      assert(!transport.receive(frame));
      assert(transport.startChannelCheck() == Status::Ok);
      assert(transport.pollChannelCheck() == ChannelState::Busy);
      assert(SX1262::scans == 0 && (SX1262::irq & RADIOLIB_SX126X_IRQ_HEADER_VALID));
    }
    testMillis = start + 150;
    assert(transport.startChannelCheck() == Status::Ok);
    assert(transport.pollChannelCheck() == ChannelState::Pending);
    assert(SX1262::scans == 1 && !SX1262::irq);
  }
}
