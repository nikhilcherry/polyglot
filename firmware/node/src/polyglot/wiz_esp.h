#pragma once
#include "polyglot/wiz.h"

namespace polyglot {

// Own one instance on the node that controls the lights. Wi-Fi is initialized
// once in setup. Radio-loop methods only consume cached network events and do
// bounded work on a nonblocking socket.
class WizLights {
 public:
  void begin();
  bool bulbsReady() const;
  bool startBulbs(uint64_t id, bool on, uint32_t now);
  BulbPoll pollBulbs(uint64_t id, uint32_t now);
  void stopBulbs(uint64_t id) { transaction_.stop(id); }
 private:
  WizPeer peers_[3]{};
  size_t count_ = 0;
  bool begun_ = false;
  uint32_t startGeneration_ = 0;
  WizTransaction transaction_;
};
}
