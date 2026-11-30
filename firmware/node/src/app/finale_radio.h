#pragma once

#if defined(POLYGLOT_FINALE) && defined(ARDUINO)

#include "link/receive_pipeline.h"
#include "polyglot/messages.h"
#include "transport/lora_transport.h"

namespace finale {

// Shared image. Only the two-node build initializes the SX1262 or runs the MAC.
class RadioRuntime {
 public:
  RadioRuntime(uint32_t nodeId, polyglot::LightServices& services);
  void begin(uint32_t now, uint32_t epoch, uint32_t highWater);
  void tick(uint32_t now);
  const char* submit(uint8_t action, uint8_t rule, uint32_t now, uint64_t& requestId);
  bool busy() const { return lights_.busy(); }
  bool ready() const;

 private:
  drivelink::transport::LoraTransport transport_;
  drivelink::link::DutyCycleLimiter duty_;
  drivelink::link::PowerControl power_;
  drivelink::link::PeerTable peers_;
  drivelink::link::ReceivePipeline receive_;
  drivelink::link::LinkManager manager_;
  polyglot::Automation lights_;
  drivelink::transport::RxFrame incoming_{};
  bool enrolled_ = false;
};

}  // namespace finale
#endif
