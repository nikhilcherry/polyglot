#include "polyglot/store.h"
#include <algorithm>
#include <cstring>

#ifdef ARDUINO
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#else
#include <openssl/sha.h>
#endif

namespace polyglot {
namespace {
constexpr size_t BANK = 16384, ENTRY = 32;
constexpr size_t DB_LOG = 2 * BANK, ALLOC_LOG = 4 * BANK;
constexpr uint32_t DB_MAGIC = 0x50474401, ALLOC_MAGIC = 0x50474101, BANK_MAGIC = 0x50474201;
constexpr size_t SECTOR = 4096;
constexpr uint32_t REMOVE_MAGIC = 0x50475201;
// Switch the exhausted snapshot to the terminal format with one NOR bit.
// Its original checksum still authenticates the base header. Old firmware
// cannot accept this bank and therefore cannot resurrect the original rules.
constexpr uint32_t TERMINAL_BANK_MAGIC = BANK_MAGIC & ~1u;
constexpr uint32_t COMMIT = 0x7fffffff;
const char* const PROTOS[] = {"", "NEC", "SAMSUNG", "LG", "PANASONIC", "SONY"};

uint32_t get32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
void put32(uint8_t* p, uint32_t v) {
  for (int i = 3; i >= 0; --i) { p[i] = uint8_t(v); v >>= 8; }
}
bool filled(const uint8_t* p, size_t n, uint8_t v) {
  return std::all_of(p, p + n, [v](uint8_t b) { return b == v; });
}
uint32_t crc(const uint8_t* p, size_t n) {
  uint32_t v = UINT32_MAX;
  while (n--) {
    v ^= *p++;
    for (int j = 0; j < 8; ++j) v = (v >> 1) ^ ((0u - (v & 1)) & 0xedb88320u);
  }
  return ~v;
}
void header(uint8_t* p, uint32_t magic, uint32_t gen, uint32_t epoch, uint32_t a, uint32_t b) {
  put32(p, magic); put32(p + 4, gen); put32(p + 8, epoch);
  put32(p + 12, a); put32(p + 16, b); put32(p + 20, crc(p, 20));
}
#ifdef ARDUINO
const esp_partition_t* partition() {
  static const auto* p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
      static_cast<esp_partition_subtype_t>(0x40), "polyglot");
  return p && p->size == StoreFlash::SIZE ? p : nullptr;
}
#endif
} // namespace
#ifdef ARDUINO
bool EspStoreFlash::read(size_t o, void* d, size_t n) {
  return partition() && esp_partition_read(partition(), o, d, n) == ESP_OK;
}
bool EspStoreFlash::program(size_t o, const void* d, size_t n) {
  return partition() && esp_partition_write(partition(), o, d, n) == ESP_OK;
}
bool EspStoreFlash::erase(size_t o, size_t n) {
  return partition() && esp_partition_erase_range(partition(), o, n) == ESP_OK;
}
#endif
bool matcherDigest(const uint8_t* data, size_t n, char hex[65]) {
  uint8_t bytes[32]{};
#ifdef ARDUINO
  if (mbedtls_sha256_ret(data, n, bytes, 0) != 0) return false;
#else
  if (!SHA256(data, n, bytes)) return false;
#endif
  constexpr char alphabet[] = "0123456789abcdef";
  for (size_t i = 0; i < sizeof(bytes); ++i) {
    hex[2*i] = alphabet[bytes[i] >> 4];
    hex[2*i+1] = alphabet[bytes[i] & 15];
  }
  hex[64] = 0;
  return true;
}

bool Store::sameFlash(size_t offset, const void* data, size_t size) {
  const auto* p = static_cast<const uint8_t*>(data);
  uint8_t buffer[192];
  while (size) {
    size_t n = std::min(sizeof(buffer), size);
    if (!flash_.read(offset, buffer, n) || memcmp(buffer, p, n)) return false;
    offset += n; p += n; size -= n;
  }
  return true;
}
bool Store::blank() {
  uint8_t erased[192];
  memset(erased, 255, sizeof(erased));
  for (size_t o = 0; o < StoreFlash::SIZE; o += sizeof(erased))
    if (!sameFlash(o, erased, std::min(sizeof(erased), StoreFlash::SIZE - o))) return false;
  return true;
}

bool Store::scan(bool allocation, Head& h) {
  h = Head{};
  const size_t width = allocation ? 2 * BANK : BANK;
  const size_t base = allocation ? ALLOC_LOG : DB_LOG;
  // Read adjacent entries in batches to bound partition API overhead at boot.
  uint8_t left[256], right[256];
  for (size_t o = 0; o < width; o += sizeof(left)) {
    if (!flash_.read(base + o, left, sizeof(left)) ||
        !flash_.read(base + width + o, right, sizeof(right))) return false;
    for (size_t i = 0; i < sizeof(left); i += ENTRY) {
      const auto* a = left + i;
      const auto* b = right + i;
      if (filled(a, ENTRY, 255) && filled(b, ENTRY, 255)) continue;
      h.next = (o + i) / ENTRY + 1;
      const uint32_t ma = get32(a + 24), mb = get32(b + 24);
      if (ma == UINT32_MAX && mb == UINT32_MAX) continue; // unpublished, even after a torn body
      if ((ma != UINT32_MAX && ma != COMMIT) || (mb != UINT32_MAX && mb != COMMIT) ||
          memcmp(a, b, 24) || !filled(a + 28, 4, 255) || !filled(b + 28, 4, 255) ||
          get32(a) != (allocation ? ALLOC_MAGIC : DB_MAGIC) || get32(a + 20) != crc(a, 20) ||
          get32(a + 4) != h.generation + 1) return false;
      const uint32_t epoch = get32(a + 8), first = get32(a + 12), second = get32(a + 16);
      if (!epoch || (h.generation && h.epoch != epoch)) return false;
      if (allocation) {
        if (!h.generation && (first || second)) return false;
        if (h.generation) {
          const bool block = first > h.first && first - h.first == 64 && second == h.second;
          const bool save = first == h.first && second > h.second && second - h.second <= 65536;
          if (!block && !save) return false;
        }
      } else if (second != PAYLOAD) return false;
      ++h.generation;
      h.published = (o + i) / ENTRY;
      h.epoch = epoch; h.first = first; h.second = second;
    }
  }
  return true;
}

bool Store::append(bool allocation, Head& h, uint32_t epoch, uint32_t first, uint32_t second) {
  const size_t width = allocation ? 2 * BANK : BANK;
  if (h.next >= width / ENTRY || h.generation == UINT32_MAX) return false;
  const size_t left = (allocation ? ALLOC_LOG : DB_LOG) + ENTRY * h.next++;
  const size_t right = left + width;
  uint8_t body[24];
  header(body, allocation ? ALLOC_MAGIC : DB_MAGIC, h.generation + 1, epoch, first, second);
  if (!writeRecord(left, right, body)) return fail();
  ++h.generation;
  h.published = h.next - 1;
  h.epoch = epoch; h.first = first; h.second = second;
  return published(allocation,h) || fail();
}

bool Store::writeRecord(size_t left, size_t right, const uint8_t body[24]) {
  uint8_t mark[4];
  put32(mark, COMMIT);
  // Once either single-bit marker is published, both checked bodies must agree.
  return flash_.program(left, body, 24) && flash_.program(right, body, 24) &&
         sameFlash(left, body, 24) && sameFlash(right, body, 24) &&
         flash_.program(left + 24, mark, 4) && flash_.program(right + 24, mark, 4) &&
         sameFlash(left + 24, mark, 4) && sameFlash(right + 24, mark, 4);
}

bool Store::published(bool allocation, const Head& head) {
  const size_t width = allocation ? 2 * BANK : BANK;
  const size_t offset = (allocation ? ALLOC_LOG : DB_LOG) + head.published * ENTRY;
  uint8_t expected[24], left[ENTRY], right[ENTRY];
  header(expected, allocation ? ALLOC_MAGIC : DB_MAGIC, head.generation, head.epoch,
         head.first, head.second);
  if (!flash_.read(offset,left,ENTRY) || !flash_.read(offset+width,right,ENTRY) ||
      memcmp(expected,left,24) || memcmp(expected,right,24)) return false;
  auto a = get32(left+24), b = get32(right+24);
  return (a == COMMIT || b == COMMIT) && (a == COMMIT || a == UINT32_MAX) &&
         (b == COMMIT || b == UINT32_MAX) && filled(left+28,4,255) && filled(right+28,4,255);
}
bool Store::readRemovals(bool terminal, bool recover) {
  // One deterministic record per ID, plus one for clear. A torn, unpublished
  // body can always be reprogrammed in place, even after repeated power cuts.
  uint8_t left[ENTRY * 4], right[sizeof(left)];
  unsigned count = 0;
  bool cleared = false;
  for (size_t first = 0; first <= 32; first += 4) {
    size_t n = std::min(size_t(4), 33 - first) * ENTRY;
    size_t offset = REMOVAL_OFFSET + first * ENTRY;
    if (!flash_.read(offset, left, n) || !flash_.read(offset + BANK, right, n)) return false;
    for (size_t i = 0; i < n; i += ENTRY) {
      const auto* a = left + i;
      const auto* b = right + i;
      if (filled(a, ENTRY, 255) && filled(b, ENTRY, 255)) continue;
      if (!terminal || !filled(a + 28, 4, 255) || !filled(b + 28, 4, 255)) return false;
      const uint32_t ma = get32(a + 24), mb = get32(b + 24);
      size_t id = first + i / ENTRY;
      uint8_t expected[24];
      header(expected, REMOVE_MAGIC, db_.generation, db_.epoch, db_.first, id);
      if (ma == UINT32_MAX && mb == UINT32_MAX) {
        // Unpublished. A retry must be able to finish the same NOR body
        // without erasing a sector that also protects confirmed removals.
        for (size_t j = 0; j < sizeof(expected); ++j)
          if ((a[j] & expected[j]) != expected[j] || (b[j] & expected[j]) != expected[j])
            return false;
        continue;
      }
      if ((ma != COMMIT && ma != UINT32_MAX) || (mb != COMMIT && mb != UINT32_MAX) ||
          memcmp(a, expected, 24) || memcmp(b, expected, 24)) return false;
      if (ma != mb) {
        // A cut after one publication bit is already binding. Restore its
        // verified twin before any readback can confirm this removal.
        if (!recover) return false; // live host fences are read-only
        const size_t missing = offset + i + 24 + (ma == COMMIT ? BANK : 0);
        const auto* marker = ma == COMMIT ? a + 24 : b + 24;
        if (!flash_.program(missing, marker, 4) || !sameFlash(missing, marker, 4)) return false;
      }
      ++count;
      if (!id) cleared = true;
      else {
        auto* rule = payload_ + RULE_OFFSET + (id - 1) * 6;
        if (!rule[0]) return false;
        memset(rule, 0, 6);
      }
    }
  }
  if (cleared) memset(payload_ + RULE_OFFSET, 0, 32 * 6);
  removals_ = count;
  return true;
}

bool Store::readSnapshot(bool recover) {
  uint8_t h[24], actual[24];
  header(h, BANK_MAGIC, db_.generation, db_.epoch, db_.second, db_.first);
  size_t o = ((db_.generation - 1) % 2) * BANK;
  if (!db_.generation || db_.epoch != alloc_.epoch || db_.second != PAYLOAD ||
      !published(true, alloc_) || !published(false, db_) || !flash_.read(o, actual, sizeof(actual)))
    return false;
  bool terminal = get32(actual) == TERMINAL_BANK_MAGIC;
  bool full = db_.next == BANK / ENTRY;
  if (terminal && full) put32(h, TERMINAL_BANK_MAGIC);
  return !memcmp(h, actual, sizeof(h)) && flash_.read(o + sizeof(h), payload_, PAYLOAD) &&
         crc(payload_, PAYLOAD) == db_.first && decode() && (!full || readRemovals(terminal, recover));
}

bool Store::boot() {
  issued_ = 0;
  removals_ = 0;
  state_ = State::Corrupt;
  if (dest_ != 1 && dest_ != 2) return false;
  if (!scan(true, alloc_) || !scan(false, db_)) return false;
  if (!alloc_.generation && !db_.generation && blank()) {
    state_ = State::Unprovisioned;
    return false;
  }
  if (!alloc_.generation || !readSnapshot(true)) return false;
  issued_ = alloc_.first; // burn every previously reserved, unused ID
  state_ = State::Ok;
  return true;
}
const char* Store::stateName() const {
  if (healthy()) return "ok";
  return state_ == State::Unprovisioned ? "unprovisioned" : "corrupt";
}
bool Store::provision(uint32_t epoch) {
  boot();
  if (!epoch || state_ != State::Unprovisioned || (dest_ != 1 && dest_ != 2)) return false;
  state_ = State::Corrupt;
  alloc_ = Head{}; db_ = Head{};
  if (!append(true, alloc_, epoch, 0, 0)) return false;
  memset(payload_, 0, PAYLOAD);
  state_ = State::Ok;
  return commit() == nullptr && boot();
}
const char* Store::commit() {
  if (!healthy()) return "store_error";
  if (db_.next == BANK / ENTRY) {
    if (db_.generation && !readSnapshot()) fail();
    return healthy() ? "full" : "store_error";
  }
  uint32_t sum = crc(payload_, PAYLOAD);
  uint8_t h[24];
  header(h, BANK_MAGIC, db_.generation + 1, alloc_.epoch, PAYLOAD, sum);
  size_t o = (db_.generation % 2) * BANK;
  constexpr size_t eraseSize = ((sizeof(h) + PAYLOAD + SECTOR - 1) / SECTOR) * SECTOR;
  static_assert(REMOVAL_OFFSET + 33 * ENTRY <= eraseSize && eraseSize <= BANK,
                "terminal records must share the immutable base payload sector");
  if (!decode() || !flash_.erase(o, eraseSize) || !flash_.program(o, h, sizeof(h)) ||
      !flash_.program(o + sizeof(h), payload_, PAYLOAD) || !sameFlash(o, h, sizeof(h)) ||
      !sameFlash(o + sizeof(h), payload_, PAYLOAD) ||
      !append(false, db_, alloc_.epoch, sum, PAYLOAD) || !readSnapshot()) {
    fail();
    return "store_error";
  }
  return nullptr;
}
const char* Store::commitRemoval(uint8_t id) {
  if (db_.next < BANK / ENTRY) return commit();
  const size_t bank = ((db_.generation - 1) % 2) * BANK;
  uint8_t magic[4], body[24];
  put32(magic, TERMINAL_BANK_MAGIC);
  header(body, REMOVE_MAGIC, db_.generation, db_.epoch, db_.first, id);
  size_t left = REMOVAL_OFFSET + id * ENTRY;
  const uint32_t expectedGeneration = generation() + 1;
  if (!flash_.program(bank, magic, sizeof(magic)) || !sameFlash(bank, magic, sizeof(magic)) ||
      !writeRecord(left, left + BANK, body) || !readSnapshot() ||
      generation() != expectedGeneration ||
      (id ? rule(id) != nullptr : !filled(payload_ + RULE_OFFSET, 32 * 6, 0))) {
    fail();
    return "store_error";
  }
  return nullptr;
}

const char* Store::verify() {
  if (!healthy() || !readSnapshot()) {
    if (healthy()) fail();
    return "store_error";
  }
  return nullptr;
}
bool Store::reserveIds() {
  if (!healthy()) return false;
  if (idsAvailable()) return true;
  if (!published(true,alloc_)) return fail();
  return alloc_.first <= UINT32_MAX - 64 && append(true, alloc_, alloc_.epoch, alloc_.first+64, alloc_.second);
}
bool Store::nextId(uint64_t& id) {
  if (!idsAvailable()) return false;
  id = uint64_t(alloc_.epoch) << 32 | ++issued_;
  return true;
}
bool Store::saveHighWater(uint64_t id) {
  if (healthy() && !published(true,alloc_)) return fail();
  uint32_t counter = uint32_t(id);
  return healthy() && (id >> 32) == alloc_.epoch && counter > alloc_.second &&
         counter - alloc_.second <= 65536 && append(true, alloc_, alloc_.epoch, alloc_.first, counter);
}

bool Store::decode() {
  for (size_t i = 0; i < EXACT_SLOTS; ++i) {
    const uint8_t* p = payload_ + i * CODE_BYTES;
    auto& code = codes_[i];
    code = DecodedCode{};
    if (filled(p, CODE_BYTES, 0)) continue;
    if (!p[0] || p[0] >= sizeof(PROTOS)/sizeof(*PROTOS)) return false;
    strcpy(code.proto, PROTOS[p[0]]);
    code.bits = p[1];
    code.value = uint64_t(get32(p + 2)) << 32 | get32(p + 6);
    if (!codeValid(code)) return false;
    for (size_t j = 0; j < i; ++j) if (sameCode(code, codes_[j])) return false;
  }
  for (size_t i = 0; i < MATCHER_SLOTS; ++i) {
    auto* p = payload_ + EXACT_SLOTS * CODE_BYTES + i * MATCHER_BYTES;
    size_t length = size_t(p[0]) * 256 + p[1];
    matchers_[i].rowCount = 0;
    digests_[i][0] = 0;
    if (length > MAX_MATCHER_BYTES || !filled(p+2+length, MAX_MATCHER_BYTES-length, 0)) return false;
    if (length && (!parseMatcher(p+2, length, matchers_[i]) ||
        !matcherDigest(p+2, length, digests_[i]))) return false;
  }
  for (size_t i = 0; i < 32; ++i) {
    const uint8_t* r = payload_ + RULE_OFFSET + i*6;
    if (filled(r, 6, 0)) continue;
    if (r[0] != 1 || r[1] != i+1 || r[2] < 1 || r[2] > 36 || r[3] != dest_ ||
        (r[4] != 240 && r[4] != 241) || r[5] != 1) return false;
    if (r[2] <= 32 ? !codes_[r[2]-1].bits : !matchers_[r[2]-33].rowCount) return false;
  }
  return true;
}

const char* Store::putCode(uint8_t slot, const DecodedCode& c) {
  if (slot < 1 || slot > 32) return "bad_slot";
  if (!memchr(c.proto, 0, sizeof(c.proto)) || !codeValid(c)) return "bad_code";
  if (auto err = verify()) return err;
  if (sameCode(c, codes_[slot-1])) return nullptr;
  for (const auto& existing : codes_) if (sameCode(existing, c)) return "in_use";
  if (referenced(slot)) return "in_use";
  uint8_t* p = payload_ + (slot-1)*CODE_BYTES;
  for (size_t i = 1; i < sizeof(PROTOS)/sizeof(*PROTOS); ++i)
    if (!strcmp(PROTOS[i], c.proto)) p[0] = uint8_t(i);
  p[1] = c.bits;
  put32(p+2, uint32_t(c.value >> 32)); put32(p+6, uint32_t(c.value));
  return commit();
}
const char* Store::putMatcher(uint8_t slot, const uint8_t* data, size_t n) {
  if (slot < 33 || slot > 36) return "bad_slot";
  if (!data || !n || n > MAX_MATCHER_BYTES) return "bad_length";
  if (auto err = verify()) return err;
  uint8_t* p = payload_ + EXACT_SLOTS * CODE_BYTES + (slot-33)*MATCHER_BYTES;
  if (n == size_t(p[0])*256+p[1] && !memcmp(data, p+2, n)) return nullptr;
  if (referenced(slot)) return "in_use";
  if (!parseMatcher(data, n, matchers_[slot-33])) {
    if (!readSnapshot()) { fail(); return "store_error"; }
    return "bad_matcher";
  }
  p[0] = uint8_t(n >> 8); p[1] = uint8_t(n);
  memcpy(p+2, data, n);
  memset(p+2+n, 0, MAX_MATCHER_BYTES-n);
  return commit();
}
} // namespace polyglot
