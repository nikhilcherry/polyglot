#include "polyglot/store.h"
#include <cstring>
namespace polyglot {

TriggerTable Store::triggers() const {
  TriggerTable t{};
  if (!healthy()) return t;
  t.generation = generation();
  for (size_t i = 0; i < EXACT_SLOTS; ++i) if (codes_[i].bits) t.codes[i] = &codes_[i];
  for (size_t i = 0; i < MATCHER_SLOTS; ++i)
    if (matchers_[i].rowCount) t.matchers[i] = &matchers_[i];
  return t;
}
const uint8_t* Store::rule(uint8_t id) const {
  if (!healthy() || id < 1 || id > 32) return nullptr;
  const auto* r = payload_ + RULE_OFFSET + 6 * (id-1);
  return r[0] ? r : nullptr;
}
const char* Store::digest(uint8_t slot) const {
  if (!healthy() || slot < 33 || slot > 36 || !digests_[slot-33][0]) return nullptr;
  return digests_[slot-33];
}
size_t Store::ruleRefs(RuleRef out[32]) const {
  size_t count = 0;
  for (uint8_t i = 1; i <= 32; ++i)
    if (const auto* r = rule(i)) out[count++] = RuleRef{r[1], r[2], true};
  return count;
}
uint8_t Store::ruleAction(uint8_t id) const {
  const auto* r = rule(id);
  return r ? r[4] : 0;
}
bool Store::referenced(uint8_t slot) const {
  for (uint8_t i = 1; i <= 32; ++i)
    if (const auto* r = rule(i)) if (r[2] == slot) return true;
  return false;
}
const char* Store::putRule(const uint8_t r[6]) {
  if (!r || r[0] != 1 || r[1] < 1 || r[1] > 32 || r[2] > 36 || r[3] != dest_ ||
      (r[4] != 240 && r[4] != 241) || r[5] != 1) return "bad_rule";
  if (auto err = verify()) return err;
  const auto t = triggers();
  if (!r[2] || (r[2] <= 32 ? !t.codes[r[2]-1] : !t.matchers[r[2]-33])) return "missing_trigger";
  if (const auto* old = rule(r[1])) return memcmp(old, r, 6) ? "in_use" : nullptr;
  memcpy(payload_ + RULE_OFFSET + 6*(r[1]-1), r, 6);
  return commit();
}
const char* Store::deleteRule(uint8_t id) {
  if (id < 1 || id > 32) return "bad_rule";
  if (auto err = verify()) return err;
  if (!rule(id)) return nullptr;
  memset(payload_ + RULE_OFFSET + (id-1)*6, 0, 6);
  return commitRemoval(id);
}
const char* Store::clearRules() {
  if (auto err = verify()) return err;
  for (uint8_t i = 1; i <= 32; ++i)
    if (rule(i)) { memset(payload_ + RULE_OFFSET, 0, 6*32); return commitRemoval(0); }
  return nullptr;
}
} // namespace polyglot
