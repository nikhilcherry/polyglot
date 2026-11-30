#pragma once
#include "polyglot/matcher_gate.h"

namespace polyglot {

class StoreFlash {
 public:
  static constexpr size_t SIZE = 128 * 1024;
  virtual ~StoreFlash() = default;
  virtual bool read(size_t offset, void* out, size_t size) = 0;
  virtual bool program(size_t offset, const void* data, size_t size) = 0;
  virtual bool erase(size_t offset, size_t size) = 0;
};

#ifdef ARDUINO
class EspStoreFlash final : public StoreFlash {
 public:
  bool read(size_t, void*, size_t) override;
  bool program(size_t, const void*, size_t) override;
  bool erase(size_t, size_t) override;
};
#endif

bool matcherDigest(const uint8_t* data, size_t size, char hex[65]);

// All methods are serialized by the node runtime. Keep static or on heap.
// The partition has two 16 KiB snapshot banks, two 16 KiB database publication
// logs and two 32 KiB allocator logs. Each log entry occupies 32 bytes in both
// copies. After the database log fills, fixed mirrored records in the snapshot
// bank tails can still remove each rule or clear them together. Neither
// ordinary publications nor removals recycle a generation or allocator ID.
class Store {
 public:
  Store(StoreFlash& flash, uint8_t dest) : flash_(flash), dest_(dest) {}
  bool boot();
  // Reconcile with the durable publication before returning a host snapshot.
  bool verifyPublished() { return verify() == nullptr; }
  // Human provisioning only, on an entirely erased partition. The person
  // provisioning a replacement chooses a fresh epoch on both peers.
  bool provision(uint32_t epoch);
  bool healthy() const { return state_ == State::Ok; }
  const char* stateName() const;
  uint32_t generation() const { return healthy() ? db_.generation + removals_ : 0; }
  uint32_t epoch() const { return alloc_.epoch; }
  uint32_t highWater() const { return healthy() ? alloc_.second : 0; }
  uint8_t destination() const { return dest_; }
  bool idsAvailable() const { return healthy() && issued_ < alloc_.first; }
  bool reserveIds();
  bool nextId(uint64_t& id);
  bool saveHighWater(uint64_t id);

  TriggerTable triggers() const;
  size_t ruleRefs(RuleRef out[32]) const;
  uint8_t ruleAction(uint8_t id) const;
  const uint8_t* rule(uint8_t id) const;
  const char* digest(uint8_t slot) const;
  bool referenced(uint8_t slot) const;
  const char* putCode(uint8_t slot, const DecodedCode& code);
  const char* putMatcher(uint8_t slot, const uint8_t* data, size_t length);
  const char* putRule(const uint8_t rule[6]);
  const char* deleteRule(uint8_t id);
  const char* clearRules();

 private:
  enum class State { Unprovisioned, Corrupt, Ok };
  struct Head {
    uint32_t generation = 0, epoch = 0, first = 0, second = 0;
    size_t next = 0, published = 0;
  };
  static constexpr size_t CODE_BYTES = 10;
  static constexpr size_t MATCHER_BYTES = 2 + MAX_MATCHER_BYTES;
  static constexpr size_t RULE_OFFSET = EXACT_SLOTS * CODE_BYTES + MATCHER_SLOTS * MATCHER_BYTES;
  static constexpr size_t PAYLOAD = RULE_OFFSET + 32 * 6;
  // Terminal records share the last payload erase sector. Erasing the
  // current bank's records also destroys its CRC-checked base snapshot.
  static constexpr size_t REMOVAL_OFFSET = ((24 + PAYLOAD + 3) / 4) * 4;
  bool scan(bool allocation, Head& head);
  bool append(bool allocation, Head& head, uint32_t epoch, uint32_t first, uint32_t second);
  bool writeRecord(size_t left, size_t right, const uint8_t body[24]);
  bool readSnapshot(bool recover = false);
  bool readRemovals(bool terminal, bool recover);
  const char* commitRemoval(uint8_t id); // 0 means clear all
  bool published(bool allocation, const Head& head);
  bool decode();
  bool sameFlash(size_t offset, const void* data, size_t size);
  bool blank();
  const char* commit();
  const char* verify();
  bool fail() { state_ = State::Corrupt; return false; }

  StoreFlash& flash_;
  uint8_t dest_;
  State state_ = State::Corrupt;
  Head alloc_, db_;
  uint32_t issued_ = 0;
  uint8_t removals_ = 0;
  uint8_t payload_[PAYLOAD]{};
  DecodedCode codes_[EXACT_SLOTS]{};
  Matcher matchers_[MATCHER_SLOTS]{};
  char digests_[MATCHER_SLOTS][65]{};
};

} // namespace polyglot
