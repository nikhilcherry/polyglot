#pragma once
#include <cstddef>
#include <cstdint>
#include "polyglot/messages.h"

namespace polyglot {

// IPv4 in host byte order. Production uses port 38899 for every peer.
struct WizPeer { uint64_t mac; uint32_t ip; uint16_t port; };
bool wizParseMac(const char* text, size_t len, uint64_t& mac);
bool wizPeersValid(const WizPeer* peers, size_t count);

class WizTransaction {
 public:
  WizTransaction() = default;
  ~WizTransaction();
  WizTransaction(const WizTransaction&) = delete;
  WizTransaction& operator=(const WizTransaction&) = delete;
  bool start(uint64_t id, bool on, uint32_t now, uint32_t localIp,
             const WizPeer* peers, size_t count);
  BulbPoll poll(uint64_t id, uint32_t now);
  void stop(uint64_t id);
  bool active() const { return id_ != 0; }

 private:
  enum class Phase : uint8_t { Discover, Set, Verify };
  struct Target {
    WizPeer peer{};
    unsigned sends = 0;
    uint32_t sentAt = 0;
    bool answered = false;
    bool echoesId = false;
  };
  bool openPhase(Phase phase);
  void closeSocket();
  bool send(Target& target, uint32_t now);
  bool receive();
  BulbPoll finish(BulbPoll outcome);

  Target targets_[3]{};
  size_t count_ = 0;
  uint64_t id_ = 0, highWater_ = 0;
  uint32_t started_ = 0, localIp_ = 0;
  int fd_ = -1;
  Phase phase_ = Phase::Discover;
  BulbPoll outcome_ = BulbPoll::Pending;
  bool on_ = false;
};
}
