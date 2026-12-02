// One authenticated BLE connection. Call only from the AC control loop.
#pragma once
#if defined(POLYGLOT_AC_REMOTE)
#include <cstddef>
#include <cstdint>

namespace finale {
class AcMcpSession {
 public:
  static constexpr size_t MAX_REQUEST = 1024, MAX_REPLY = 2048;
  using Handler = void (*)(const char* command, char* result, size_t size);
  using Reply = char[MAX_REPLY + 1];
  void reset();
  void setBoardRole(char role) { isNodeB_ = role == 'B'; }
  bool pending() const { return pendingId_[0] != 0; }
  // Reply length excludes LF. Zero means notification or waiting for hardware.
  size_t request(const char* line, size_t length, Handler handle, Reply& reply);
  size_t complete(const char* boardResult, Reply& reply);

 private:
  enum class Phase { New, Initializing, Ready } phase_ = Phase::New;
  enum class IdCheck { Fresh, Duplicate, Full };
  IdCheck rememberNumber(int64_t id);
  IdCheck rememberString(const char* id);
  struct Range { int64_t first, last; };
  Range numbers_[8]{};
  uint64_t strings_[64]{};
  size_t numberCount_ = 0, stringCount_ = 0;
  char pendingId_[133]{};
  bool pendingStatus_ = false, isNodeB_ = false;
};
}
#endif
