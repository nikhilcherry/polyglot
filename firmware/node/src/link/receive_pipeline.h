// Inbound path: transport frame bytes -> validated, de-duplicated DriveLink packet.
// Pure C++ (time is passed in). Peer tracking will hook in here in the next stage.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "link/duplicate_filter.h"
#include "protocol/codec.h"

namespace drivelink::link {

enum class RxOutcome : uint8_t {
  Accepted,
  Malformed,  // failed decode; see RxResult::decodeResult
  OwnPacket,  // carries our own node ID (echo or ID collision): never accepted
  Rejected,   // valid packet dropped by the duplicate filter; see RxResult::seqVerdict
};

const char* rxOutcomeName(RxOutcome o);

struct RxResult {
  RxOutcome outcome = RxOutcome::Malformed;
  protocol::DecodeResult decodeResult = protocol::DecodeResult::TooShort;
  SeqVerdict seqVerdict = SeqVerdict::New;
};

struct RxStats {
  uint32_t accepted = 0;
  uint32_t malformed = 0;
  uint32_t ownPackets = 0;
  uint32_t duplicates = 0;
  uint32_t tooOld = 0;
  uint32_t senderRestarts = 0;
  // Malformed packets broken down by DecodeResult (index = enum value).
  uint32_t malformedByReason[static_cast<size_t>(protocol::DecodeResult::ReservedFlags) + 1] = {};
};

class ReceivePipeline {
 public:
  explicit ReceivePipeline(uint32_t ownNodeId) : ownNodeId_(ownNodeId) {}

  // On Accepted, `packet` holds the decoded packet.
  RxResult process(const uint8_t* frame, size_t length, uint32_t nowMs, protocol::Packet& packet);

  const RxStats& stats() const { return stats_; }

 private:
  uint32_t ownNodeId_;
  DuplicateFilter filter_;
  RxStats stats_;
};

}  // namespace drivelink::link
