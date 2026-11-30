// The two v1 light-control messages. All integers are big-endian.
#pragma once
#include "config/node_roles.h"
#include "protocol/codec.h"

namespace drivelink::protocol::lights {
constexpr uint8_t FIRE = 3, RESULT = 4, VERSION = 1;
constexpr uint8_t FIRE_LEN = 13, RESULT_LEN = 15;
enum Status : uint8_t { Confirmed = 1, BadRequest = 128, Unconfirmed, Busy, Unavailable, StorageError };

inline bool validAction(uint8_t slot) { return slot == 240 || slot == 241; }
inline bool validStatus(uint8_t s) { return s == Confirmed || (s >= BadRequest && s <= StorageError); }

inline uint32_t enrolled(char role) {
  uint32_t a = 0, b = 0;
  for (const auto& e : node_roles::KNOWN_NODES) {
    if (!e.nodeId || (e.role != 'A' && e.role != 'B')) return 0;
    auto& id = e.role == 'A' ? a : b;
    if (id) return 0;
    id = e.nodeId;
  }
  if (!a || !b || a == b) return 0;
  return role == 'A' ? a : (role == 'B' ? b : 0);
}

struct Message {
  uint64_t id = 0;
  uint8_t rule = 0;
  uint8_t action = 0;   // FIRE
  uint8_t status = 0;   // RESULT
  uint16_t seq = 0;     // original FIRE sequence
  uint32_t stamp = 0;   // original FIRE timestamp, for byte-identical retries
};

inline bool decode(const Packet& p, uint32_t receiver, Message& m) {
  if (p.header.type != MessageType::Polyglot || !receiver || !p.header.senderId) return false;
  const auto* d = p.payload;
  const bool fire = d[0] == FIRE;
  if ((!fire && d[0] != RESULT) || d[4] != VERSION ||
      p.payloadLength != (fire ? FIRE_LEN : RESULT_LEN) ||
      p.header.flags != (fire ? FLAG_ACK_REQUESTED : 0) || d[1] != (fire ? 2 : 1) ||
      p.header.senderId != enrolled(fire ? 'A' : 'B') || receiver != enrolled(fire ? 'B' : 'A')) return false;
  m = {};
  for (unsigned i = 5; i < 13; ++i) m.id = (m.id << 8) | d[i];
  if (!(m.id >> 32) || !static_cast<uint32_t>(m.id)) return false;
  m.rule = fire ? d[3] : d[2];
  if (m.rule > 32) return false;
  if (fire) {
    m.action = d[2];
    m.seq = p.header.seq;
    m.stamp = p.header.timestampMs;
    return validAction(m.action);
  }
  m.status = d[3];
  m.seq = static_cast<uint16_t>((d[13] << 8) | d[14]);
  return validStatus(m.status);
}

inline Packet packet(const Message& m, bool fire) {
  Packet p;
  p.header.type = MessageType::Polyglot;
  p.header.flags = fire ? FLAG_ACK_REQUESTED : 0;
  p.payloadLength = fire ? FIRE_LEN : RESULT_LEN;
  auto* d = p.payload;
  d[0] = fire ? FIRE : RESULT;
  d[1] = fire ? 2 : 1;
  d[2] = fire ? m.action : m.rule;
  d[3] = fire ? m.rule : m.status;
  d[4] = VERSION;
  for (unsigned i = 0; i < 8; ++i) d[5 + i] = static_cast<uint8_t>(m.id >> (56 - 8*i));
  if (!fire) {
    d[13] = static_cast<uint8_t>(m.seq >> 8);
    d[14] = static_cast<uint8_t>(m.seq);
  }
  return p;
}
}  // namespace drivelink::protocol::lights
