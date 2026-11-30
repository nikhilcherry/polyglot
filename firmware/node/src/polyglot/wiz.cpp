#include "polyglot/wiz.h"
#include "polyglot/wiz_reply.h"
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#ifdef ARDUINO_ARCH_ESP32
#include <lwip/inet.h>
#include <lwip/sockets.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace polyglot {
bool wizParseMac(const char* text, size_t len, uint64_t& mac) {
  if (!text || len != 12) return false;
  uint64_t parsed = 0;
  for (size_t i = 0; i < len; ++i) {
    unsigned c = static_cast<unsigned char>(text[i]);
    unsigned digit;
    if (c >= '0' && c <= '9') digit = c - '0';
    else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
    else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
    else return false;
    parsed = (parsed << 4) | digit;
  }
  if (!parsed || (parsed & (1ULL << 40))) return false;
  mac = parsed;
  return true;
}

bool wizPeersValid(const WizPeer* peers, size_t count) {
  if (!peers || !count || count > 3) return false;
  for (size_t i = 0; i < count; ++i) {
    const auto& peer = peers[i];
    if (!peer.mac || peer.mac >> 48 || (peer.mac & (1ULL << 40)) || !peer.port ||
        !(peer.ip >> 24) || (peer.ip >> 28) >= 14) return false;
    for (size_t j = 0; j < i; ++j)
      if (peers[j].mac == peer.mac ||
          (peers[j].ip == peer.ip && peers[j].port == peer.port)) return false;
  }
  return true;
}

WizTransaction::~WizTransaction() { closeSocket(); }

void WizTransaction::closeSocket() {
  if (fd_ >= 0) {
    close(fd_);
    fd_ = -1;
  }
}

bool WizTransaction::openPhase(Phase phase) {
  closeSocket();
  phase_ = phase;
  fd_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd_ < 0 || fcntl(fd_, F_SETFL, O_NONBLOCK) < 0) return false;
  // Disjoint discovery/set/verification return ports. The durable counter
  // rotates the port even across reboot. Refuse a busy port, never SO_REUSEADDR.
  const uint16_t port = static_cast<uint16_t>(16384 + 16384 * static_cast<unsigned>(phase) +
                                               ((static_cast<uint32_t>(id_) - 1) % 16384));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(localIp_);
  address.sin_port = htons(port);
  if (bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) return false;
  for (size_t i = 0; i < count_; ++i) {
    targets_[i].answered = false;
    targets_[i].sends = 0;
  }
  return true;
}

bool WizTransaction::start(uint64_t id, bool on, uint32_t now, uint32_t localIp,
                           const WizPeer* peers, size_t count) {
  if (active() || id <= highWater_ || !static_cast<uint32_t>(id) || !localIp ||
      !wizPeersValid(peers, count)) return false;
  highWater_ = id;
  id_ = id;
  started_ = now;
  on_ = on;
  localIp_ = localIp;
  count_ = count;
  outcome_ = BulbPoll::Pending;
  for (size_t i = 0; i < count; ++i) targets_[i] = {peers[i]};
  if (openPhase(Phase::Discover)) return true;
  stop(id);
  return false;
}

void WizTransaction::stop(uint64_t id) {
  if (!id || id != id_) return;
  closeSocket();
  id_ = 0;
}

BulbPoll WizTransaction::finish(BulbPoll outcome) {
  closeSocket();
  outcome_ = outcome;
  return outcome;
}

bool WizTransaction::send(Target& target, uint32_t now) {
  const bool set = phase_ == Phase::Set;
  char payload[96];
  const int n = std::snprintf(payload, sizeof(payload),
      "{\"method\":\"%s\",\"id\":%lu,\"params\":%s}", set ? "setPilot" : "getPilot",
      static_cast<unsigned long>(static_cast<uint32_t>(id_)),
      set ? (on_ ? "{\"state\":true}" : "{\"state\":false}") : "{}");
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(target.peer.ip);
  address.sin_port = htons(target.peer.port);
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(payload) ||
      sendto(fd_, payload, n, 0, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != n)
    return false;
  ++target.sends;
  target.sentAt = now;
  return true;
}

bool WizTransaction::receive() {
  sockaddr_in source{};
  socklen_t len = sizeof(source);
  char buffer[769];
  const auto n = recvfrom(fd_, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&source), &len);
  if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
  if (n == 0 || static_cast<size_t>(n) == sizeof(buffer) || len != sizeof(source) ||
      source.sin_family != AF_INET) return true;
  for (size_t i = 0; i < count_; ++i) {
    auto& t = targets_[i];
    if (!t.sends || t.answered || t.peer.ip != ntohl(source.sin_addr.s_addr) ||
        t.peer.port != ntohs(source.sin_port)) continue;
    wiz_detail::Reply reply;
    const bool set = phase_ == Phase::Set;
    if (!wiz_detail::parseReply({buffer, static_cast<size_t>(n)}, set,
                                 static_cast<uint32_t>(id_), reply)) break;
    // After the first complete port cycle a no-ID reply could refer to an
    // earlier counter. Require an echo, starting at discovery (before any set).
    if ((reply.hasMac && reply.mac != t.peer.mac) ||
        ((t.echoesId || static_cast<uint32_t>(id_) > 16384) && !reply.hasId)) break;
    t.echoesId |= reply.hasId;
    if (reply.rejected || (set && !reply.success)) return false;
    t.answered = phase_ != Phase::Verify || reply.state == on_;
    break;
  }
  return true;
}

BulbPoll WizTransaction::poll(uint64_t id, uint32_t now) {
  if (!id || id != id_) return BulbPoll::Unconfirmed;
  if (outcome_ != BulbPoll::Pending) return outcome_;
  if (now - started_ >= 2000 || !receive()) return finish(BulbPoll::Unconfirmed);
  bool complete = true;
  for (size_t i = 0; i < count_; ++i) {
    auto& target = targets_[i];
    if (target.answered) continue;
    complete = false;
    if (!target.sends || (phase_ != Phase::Set && target.sends < 3 &&
                          now - target.sentAt >= 150)) {
      if (!send(target, now)) return finish(BulbPoll::Unconfirmed);
      break; // at most one outbound packet per tick
    }
  }
  if (complete) {
    if (phase_ == Phase::Verify) return finish(BulbPoll::AllConfirmed);
    if (!openPhase(phase_ == Phase::Discover ? Phase::Set : Phase::Verify))
      return finish(BulbPoll::Unconfirmed);
  }
  return BulbPoll::Pending;
}
}
