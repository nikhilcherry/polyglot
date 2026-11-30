#pragma once

#include "link/receive_pipeline.h"
#include "polyglot/messages.h"
namespace finale {

template<class Clock>
void pumpRadio(drivelink::transport::Transport& transport,
               drivelink::link::ReceivePipeline& receive, drivelink::link::LinkManager& link,
               polyglot::Automation& lights, Clock nowMs) {
  drivelink::transport::RxFrame incoming;
  for (unsigned i = 0; i < 4 && transport.receive(incoming); ++i) {
    drivelink::protocol::Packet packet;
    auto result = receive.process(incoming.data, incoming.length, incoming.receivedAtMs, packet);
    if (result.outcome == drivelink::link::RxOutcome::Accepted) {
      link.onPacket(packet, incoming.quality, incoming.receivedAtMs, incoming.receiptUncertaintyMs);
    } else if (result.outcome == drivelink::link::RxOutcome::Rejected &&
               result.seqVerdict == drivelink::link::SeqVerdict::Duplicate) {
      link.onDuplicate(packet, incoming.quality, incoming.receivedAtMs);
    }
  }
  // receive() timestamps the frame during I/O. Its callbacks must precede
  // sampling the clock for the reservation, save and link deadlines.
  lights.tick(nowMs());
  link.tick(nowMs());
}
} // namespace finale

#if defined(POLYGLOT_FINALE) && defined(ARDUINO)
#include "transport/lora_transport.h"

namespace finale {

// Shared image. Only the two-node build initializes the SX1262 or runs the MAC.
class RadioRuntime {
 public:
  RadioRuntime(uint32_t nodeId, polyglot::LightServices& services);
  void begin(uint32_t now, uint32_t epoch, uint32_t highWater);
  void tick();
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
  bool enrolled_ = false;
};

}  // namespace finale
#endif
