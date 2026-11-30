#include "receive_pipeline.h"
#include "protocol/polyglot_payload.h"

namespace drivelink::link {

const char* rxOutcomeName(RxOutcome o) {
  switch (o) {
    case RxOutcome::Accepted:  return "ACCEPTED";
    case RxOutcome::Malformed: return "MALFORMED";
    case RxOutcome::OwnPacket: return "OWN_PACKET";
    case RxOutcome::Rejected:  return "REJECTED";
  }
  return "?";
}

RxResult ReceivePipeline::process(const uint8_t* frame, size_t length, uint32_t nowMs,
                                  protocol::Packet& packet) {
  RxResult r;
  r.decodeResult = protocol::decode(frame, length, packet);
  if (r.decodeResult != protocol::DecodeResult::Ok) {
    r.outcome = RxOutcome::Malformed;
    stats_.malformed++;
    stats_.malformedByReason[static_cast<size_t>(r.decodeResult)]++;
    return r;
  }

  if (packet.header.senderId == ownNodeId_) {
    r.outcome = RxOutcome::OwnPacket;
    stats_.ownPackets++;
    return r;
  }

  // These messages have their own durable identity. An old DriveLink sequence
  // may be reused after reboot. Keep malformed traffic out of both filters.
  if (packet.header.type == protocol::MessageType::Polyglot) {
    protocol::lights::Message m;
    if (!protocol::lights::decode(packet, ownNodeId_, m)) {
      r.outcome = RxOutcome::Rejected;
      return r;
    }
    r.outcome = RxOutcome::Accepted;
    stats_.accepted++;
    return r;
  }
  r.seqVerdict =
      filter_.check(packet.header.senderId, packet.header.seq, packet.header.timestampMs, nowMs);
  switch (r.seqVerdict) {
    case SeqVerdict::Duplicate:
      stats_.duplicates++;
      r.outcome = RxOutcome::Rejected;
      return r;
    case SeqVerdict::TooOld:
      stats_.tooOld++;
      r.outcome = RxOutcome::Rejected;
      return r;
    case SeqVerdict::SenderRestarted:
      stats_.senderRestarts++;
      break;
    case SeqVerdict::New:
    case SeqVerdict::Late:
      break;
  }

  stats_.accepted++;
  r.outcome = RxOutcome::Accepted;
  return r;
}

}  // namespace drivelink::link
