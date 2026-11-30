// Volatile event log for standalone runs: a fixed-size ring of packed PktEvent rows.
//
// THIS IS RAM. Nothing here survives a reset or power-off, and the code never says otherwise:
// the dump header carries storage=RAM, persisted=0 and the number of rows overwritten when the ring
// wrapped. Rows replay through the same formatter as the live FT lines, so a dump is directly
// readable by the analysis tools.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "field/field_format.h"

namespace drivelink::field {

// Small table of the distinct strings used by events (kind, type, dir, status). Index 0 = no value.
class StringPool {
 public:
  static constexpr uint8_t CAPACITY = 64;
  static constexpr size_t MAX_LEN = 31;

  uint8_t intern(const char* s);          // copies; returns the index (never fails: last slot = "POOL_FULL")
  const char* get(uint8_t index) const;   // nullptr for index 0; stable pointer otherwise
  uint8_t used() const { return count_; }

 private:
  char text_[CAPACITY][MAX_LEN + 1] = {};
  uint8_t count_ = 1;  // slot 0 reserved
};

struct LogRow {
  uint32_t ms;
  uint32_t peer;
  uint32_t airMeasUs;
  uint32_t airCalcUs;
  uint32_t latMs;
  uint16_t seq;
  int16_t rssiDeci;
  int16_t snrCenti;
  uint16_t flags;
  int8_t txDbm;
  uint8_t kind, type, dir, status;
};

class LogRing {
 public:
  LogRing(LogRow* storage, size_t capacity) : rows_(storage), cap_(capacity) {}

  void push(const PktEvent& e);
  size_t size() const { return count_; }
  size_t capacity() const { return cap_; }
  uint32_t overwritten() const { return overwritten_; }
  uint32_t totalPushed() const { return total_; }
  // i = 0 is the OLDEST row still held. nodeId is stamped on every row (one board, one node).
  bool get(size_t i, uint32_t nodeId, PktEvent& out) const;
  StringPool& pool() { return pool_; }

 private:
  LogRow* rows_;
  size_t cap_;
  size_t head_ = 0;   // next write position
  size_t count_ = 0;
  uint32_t overwritten_ = 0;
  uint32_t total_ = 0;
  StringPool pool_;
};

// ---- dump framing (all written by the firmware, parsed by tools/outdoor_test/import_dump.py) ----
// FD begin node=<id> storage=RAM persisted=0 rows=<n> overwritten=<m> total=<t> uptime_ms=<u> capacity=<c>
// FT,...        (rows, oldest first, same columns as the live FT lines)
// FD end rows=<n> skipped=<events that happened during the dump and were not logged>
size_t formatDumpBegin(char* buf, size_t n, uint32_t nodeId, const LogRing& ring, uint32_t uptimeMs);
size_t formatDumpEnd(char* buf, size_t n, size_t rows, uint32_t skipped);

}  // namespace drivelink::field
