#include "finale_radio.h"

#if defined(POLYGLOT_FINALE) && defined(ARDUINO)
#include <esp_random.h>

#include "config/link_config.h"
#include "config/node_roles.h"
#include "config/radio_config.h"

namespace finale {
using namespace drivelink;
namespace rc = radio_config;
namespace lc = link_config;

RadioRuntime::RadioRuntime(uint32_t nodeId, polyglot::LightServices& services)
    : duty_(rc::DUTY_CYCLE_WINDOW_MS, rc::DUTY_CYCLE_ENFORCED_PERMILLE),
      power_(link::ApcConfig{rc::TX_POWER_MIN_DBM, rc::TX_POWER_MAX_DBM, rc::TX_POWER_INITIAL_DBM,
                             rc::APC_TARGET_MARGIN_DB, rc::APC_HYSTERESIS_DB, rc::APC_MAX_STEP_DB,
                             rc::APC_SNR_REQUIRED_DB, rc::APC_SENSITIVITY_DBM, rc::APC_MISSES_BEFORE_STEP_UP}),
      peers_(lc::LINK_TIMEOUT_MS, lc::PEER_FORGET_MS),
      receive_(nodeId),
      manager_(link::LinkConfig{nodeId, rc::PING_INTERVAL_MS, rc::PING_JITTER_MS,
                                lc::PONG_TIMEOUT_MS, lc::PONG_DELAY_MIN_MS, lc::PONG_DELAY_MAX_MS,
                                lc::ACK_TURNAROUND_MS},
               link::defaultMacConfig(nodeId), transport_, duty_, power_, peers_, &esp_random),
      lights_(manager_, services),
      enrolled_(node_roles::roleFor(nodeId) != node_roles::UNASSIGNED) {}

void RadioRuntime::begin(uint32_t now, uint32_t epoch, uint32_t highWater) {
  lights_.begin(now, epoch, highWater);
#ifndef POLYGLOT_ONE_NODE
  if (enrolled_ && epoch != 0 && transport_.begin() == transport::Status::Ok) manager_.begin(now);
#endif
}

bool RadioRuntime::ready() const {
#ifdef POLYGLOT_ONE_NODE
  return enrolled_;
#else
  return enrolled_ && transport_.ready();
#endif
}

const char* RadioRuntime::submit(uint8_t action, uint8_t rule, uint32_t now, uint64_t& requestId) {
  if (!ready()) return "unavailable";
  return lights_.submit(action, rule, now, requestId);
}

void RadioRuntime::tick(uint32_t now) {
#ifndef POLYGLOT_ONE_NODE
  if (transport_.ready()) {
    for (unsigned i = 0; i < 4 && transport_.receive(incoming_); ++i) {
      protocol::Packet packet;
      const auto result = receive_.process(incoming_.data, incoming_.length, incoming_.receivedAtMs, packet);
      if (result.outcome == link::RxOutcome::Accepted) {
        manager_.onPacket(packet, incoming_.quality, incoming_.receivedAtMs);
      } else if (result.outcome == link::RxOutcome::Rejected && result.seqVerdict == link::SeqVerdict::Duplicate) {
        manager_.onDuplicate(packet, incoming_.quality, incoming_.receivedAtMs);
      }
    }
  }
#endif
  lights_.tick(now);
#ifndef POLYGLOT_ONE_NODE
  if (transport_.ready()) manager_.tick(now);
#endif
}

}  // namespace finale
#endif
