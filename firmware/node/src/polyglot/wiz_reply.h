#pragma once
#include <cstddef>
#include <string_view>
#include "polyglot/wiz.h"

namespace polyglot::wiz_detail {

// Small bounded subset of WiZ JSON. A pilot result is a flat object. Common
// extra scalar metadata (rssi, sceneId, dimming, src, ...) may be present.
// Escaped/non-ASCII strings, duplicate keys and unsupported shapes fail closed.
enum class Kind { String, Number, Boolean, Null, Object };
struct Value { Kind kind; std::string_view raw; };
class Object {
 public:
  bool parse(std::string_view input) {
    text_ = input;
    if (!eat('{')) return false;
    if (eat('}')) return done();
    do {
      std::string_view key;
      if (size_ == 32 || !quoted(key) || find(key) || !eat(':')) return false;
      auto& field = fields_[size_++];
      field.key = key;
      if (!value(field.value)) return false;
    } while (eat(','));
    return eat('}') && done();
  }
  size_t size() const { return size_; }
  const Value* find(std::string_view key) const {
    for (size_t i = 0; i < size_; ++i)
      if (fields_[i].key == key) return &fields_[i].value;
    return nullptr;
  }
 private:
  struct Field { std::string_view key; Value value; };
  Field fields_[32];
  size_t size_ = 0;
  std::string_view text_;

  void trim() {
    auto i = text_.find_first_not_of(" \n\r\t");
    text_.remove_prefix(i == text_.npos ? text_.size() : i);
  }
  bool done() { trim(); return text_.empty(); }
  bool eat(char c) {
    trim();
    if (text_.empty() || text_.front() != c) return false;
    text_.remove_prefix(1);
    return true;
  }
  bool quoted(std::string_view& out) {
    if (!eat('"')) return false;
    size_t len = 0;
    for (unsigned char c : text_) {
      if (c == '"') {
        out = text_.substr(0, len);
        text_.remove_prefix(len + 1);
        return true;
      }
      if (c < 32 || c > 126 || c == '\\') return false;
      ++len;
    }
    return false;
  }
  bool value(Value& v) {
    trim();
    if (text_.empty()) return false;
    if (text_[0] == '"') {
      v.kind = Kind::String;
      return quoted(v.raw);
    }
    if (text_[0] == '{') {
      // Extract one flat object, respecting braces inside strings. Validate its
      // members separately when the caller consumes the result.
      size_t i = 1;
      bool quotedField = false;
      for (; i < text_.size(); ++i) {
        char c = text_[i];
        if (c == '\\') return false;
        if (c == '"') quotedField = !quotedField;
        if (!quotedField && c == '{') return false;
        if (!quotedField && c == '}') break;
      }
      if (i == text_.size()) return false;
      v = {Kind::Object, text_.substr(0, i + 1)};
      text_.remove_prefix(i + 1);
      return true;
    }
    auto n = text_.find_first_of(",} \t\n\r");
    auto s = text_.substr(0, n);
    if (s == "true" || s == "false") v = {Kind::Boolean, s};
    else if (s == "null") v = {Kind::Null, s};
    else {
      auto digits = s;
      if (!digits.empty() && digits.front() == '-') digits.remove_prefix(1);
      if (digits.empty() || digits.find_first_not_of("0123456789") != digits.npos ||
          (digits.size() > 1 && digits.front() == '0')) return false;
      v = {Kind::Number, s};
    }
    text_.remove_prefix(s.size());
    return true;
  }
};

struct Reply {
  bool hasId = false, hasMac = false, state = false, success = false, rejected = false;
  uint64_t mac = 0;
};
inline bool parseReply(std::string_view packet, bool set, uint32_t id, Reply& out) {
  Object envelope;
  if (!envelope.parse(packet)) return false;
  const auto* env = envelope.find("env");
  if ((env && env->kind != Kind::String) ||
      envelope.size() != 2u + (env != nullptr) + (envelope.find("id") != nullptr)) return false;
  const auto* method = envelope.find("method");
  if (!method || method->kind != Kind::String ||
      method->raw != (set ? "setPilot" : "getPilot")) return false;
  if (const auto* field = envelope.find("id")) {
    if (field->kind != Kind::Number) return false;
    // Compare canonical decimal digits without narrowing or accepting strings.
    uint64_t parsed = 0;
    for (char c : field->raw) {
      if (c < '0' || c > '9') return false;
      parsed = parsed * 10 + static_cast<unsigned>(c - '0');
      if (parsed > UINT32_MAX) return false;
    }
    if (parsed != id) return false;
    out.hasId = true;
  }
  const auto* result = envelope.find("result");
  if (const auto* error = envelope.find("error")) {
    Object detail;
    if (result || error->kind != Kind::Object || !detail.parse(error->raw)) return false;
    const auto* code = detail.find("code");
    const auto* message = detail.find("message");
    if (!code || code->kind != Kind::Number || !message || message->kind != Kind::String)
      return false;
    out.rejected = true;
    return true;
  }
  Object pilot;
  if (!result || result->kind != Kind::Object || !pilot.parse(result->raw)) return false;
  if (const auto* field = pilot.find("mac")) {
    if (field->kind != Kind::String || !wizParseMac(field->raw.data(),field->raw.size(),out.mac))
      return false;
    out.hasMac = true;
  }
  const auto* field = pilot.find(set ? "success" : "state");
  if (!field || field->kind != Kind::Boolean || (!set && !out.hasMac)) return false;
  if (set) out.success = field->raw == "true";
  else {
    if (pilot.find("success")) return false;
    out.state = field->raw == "true";
  }
  return true;
}
}
