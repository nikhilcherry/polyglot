// Thin ctypes bridge. Every socket opened through this harness binds 127.0.0.1.
#include "polyglot/wiz.h"
#include "polyglot/wiz_connection.h"

using namespace polyglot;

extern "C" {
void* wiz_new() { return new WizTransaction(); }
void wiz_delete(void* ptr) { delete static_cast<WizTransaction*>(ptr); }
bool wiz_start(void* ptr, uint64_t id, bool state, uint32_t now, const uint16_t* ports, size_t count) {
  WizPeer peers[3]{};
  for (size_t i = 0; i < count && i < 3; ++i)
    peers[i] = {0x020000000001ULL + i, 0x7f000001, ports[i]};
  return static_cast<WizTransaction*>(ptr)->start(id,state,now,0x7f000001,peers,count);
}
int wiz_poll(void* ptr, uint64_t id, uint32_t now) {
  return static_cast<int>(static_cast<WizTransaction*>(ptr)->poll(id,now));
}
void wiz_stop(void* ptr, uint64_t id) { static_cast<WizTransaction*>(ptr)->stop(id); }
}

extern "C" bool wiz_disconnect_latched() {
  WizConnection network;
  WizConnection::Snapshot snapshot{};
  uint32_t now = UINT32_MAX - 500;
  const auto clock = [&] { return now; };
  const auto read = [&](bool active, uint32_t version) {
    return network.read(clock, active, version, snapshot);
  };
  if (read(false, 0)) return false;
  network.update(0x7f000001, 0xff000000, now);
  ++now;
  if (read(false, 0)) return false;
  now += 1999;
  if (!read(false, 0)) return false;
  const uint32_t pinned = snapshot.generation;
  network.update(0, 0, ++now);
  network.update(0x7f000001, 0xff000000, ++now);
  if (read(true, pinned) || read(false, 0)) return false;
  now += 2000;
  return !read(true, pinned) && read(false, 0) && snapshot.generation != pinned;
}
