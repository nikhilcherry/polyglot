// Bench role assignment: maps each verified board's node ID to its role label.
// Node ID = low 4 bytes of the factory base MAC (provisional; see decision D-005).
// Values measured with the hw_probe firmware on 2026-11-05 (docs/hardware-notes.md).
#pragma once

#include <stdint.h>

namespace drivelink::node_roles {

struct Entry {
  uint32_t nodeId;
  char role;
};

constexpr Entry KNOWN_NODES[] = {
    {0xC1E2B70C, 'A'},  // board 1, MAC E8:3D:C1:E2:B7:0C
    {0xC1E2B358, 'B'},  // board 2, MAC E8:3D:C1:E2:B3:58
};

constexpr char UNASSIGNED = '?';

constexpr char roleFor(uint32_t nodeId) {
  for (const Entry& e : KNOWN_NODES) {
    if (e.nodeId == nodeId) return e.role;
  }
  return UNASSIGNED;
}

}  // namespace drivelink::node_roles
