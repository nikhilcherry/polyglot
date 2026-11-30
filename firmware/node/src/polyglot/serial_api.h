#pragma once
#include "polyglot/store.h"

namespace polyglot {

class SerialServices {
 public:
  virtual ~SerialServices() = default;
  virtual bool actionBusy() const = 0;
  virtual bool executionAllowed() const { return true; }
  virtual const char* submit(uint8_t action, uint64_t& id) = 0;
  virtual void nonce(char out[33]) = 0;
};

class SerialApi {
 public:
  SerialApi(Store& store, CaptureEngine& capture, SerialServices& services, const char* boot,
            bool simulated = false)
      : store_(store), capture_(capture), services_(services), boot_(boot), simulated_(simulated) {}
  bool accepting() const { return !size_ && !stopping_; }
  void feed(char byte, uint64_t nowUs);
  void tick(uint64_t nowUs);
  const char* reply() const { return size_ ? reply_ : nullptr; }
  size_t replySize() const { return size_; } // includes LF
  uint32_t throughSeq() const { return through_; }
  void refreshReplyHealth(); // immediately before handing byte 0 to the writer
  void consumeReply();
  void disconnect(); // clears USB state, leaves any orphan experiment for a verified stop
  bool uploadActive() const { return upload_.id[0] != 0; }

 private:
  void dispatch(uint64_t nowUs);
  void startReply();
  void error(const char* code);
  void add(const char* fmt, ...);
  void finish();
  void writeCode(const DecodedCode& c);
  void writeRule(const uint8_t* r);
  void writeHealth();
  void writeFence(const Fence& f);
  void stop(uint64_t nowUs);
  const char* remember(uint32_t id);

  Store& store_;
  CaptureEngine& capture_;
  SerialServices& services_;
  const char* boot_;
  bool simulated_;
  char line_[514]{};
  size_t used_ = 0;
  bool discard_ = false;
  char session_[33]{}, requestSession_[33]{};
  uint32_t req_ = 0;
  // Consecutive host IDs use one range for the entire session. Permit
  // out-of-order unique IDs within a bounded number of disjoint ranges.
  struct Range { uint32_t lo, hi; };
  Range seen_[32]{};
  size_t seenCount_ = 0;
  bool stopping_ = false;
  uint64_t stopSince_ = 0;
  char stopId_[33]{};
  struct {
    char id[33]{}, sha[65]{};
    uint8_t slot = 0;
    size_t length = 0, offset = 0;
    uint64_t lastUs = 0;
    uint8_t bytes[MAX_MATCHER_BYTES]{};
  } upload_;

  char reply_[4608]{};
  size_t size_ = 0, lossAt_ = 0;
  bool exceeded_ = false;
  uint32_t through_ = UINT32_MAX, fenceLossCount_ = 0;
};
} // namespace polyglot
