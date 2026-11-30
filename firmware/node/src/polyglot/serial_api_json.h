#pragma once
#include <cstdint>
#include <cstring>
#include <string_view>

// Fixed-capacity parser for the canonical USB command vocabulary. Every legal
// string/field is unescaped ASCII. Keep slices into the receive line and the
// end token of each subtree, so duplicate-key and exact-shape checks never
// allocate or depend on an external parser's duplicate-key behavior.
namespace polyglot::usb {
using View = std::string_view;
struct Token {
  uint16_t begin = 0, size = 0;
  uint8_t end = 0;
  char type = 0;
};
class Json {
 public:
  Json(const char* line, size_t n) : data_(line), n_(n) {}
  bool parse() {
    if (!value(0) || tok_[1].type != '{') return false;
    space();
    return pos_ == n_;
  }
  char type(unsigned i) const { return tok_[i].type; }
  View str(unsigned i) const {
    return type(i) == '"' ? View(data_+tok_[i].begin, tok_[i].size) : View{};
  }
  int integer(unsigned i) const {
    if (type(i) != 'n') return -1;
    int v = 0;
    for (char c : View(data_+tok_[i].begin, tok_[i].size)) {
      if (c < '0' || c > '9' || v > (INT32_MAX-(c-'0'))/10) return -1;
      v = v*10+c-'0';
    }
    return v;
  }
  unsigned field(View key, unsigned object = 1) const {
    if (type(object) != '{') return 0;
    for (unsigned i = object+1; i < tok_[object].end; i = tok_[i+1].end)
      if (str(i) == key) return i+1;
    return 0;
  }
  size_t children(unsigned id) const {
    size_t count = 0;
    for (unsigned i = id+1; i < tok_[id].end; i = tok_[i].end) ++count;
    return count;
  }

 private:
  void space() {
    while (pos_ < n_ && (data_[pos_] == ' ' || data_[pos_] == '\t' || data_[pos_] == '\r')) ++pos_;
  }
  bool take(char c) {
    space();
    if (pos_ == n_ || data_[pos_] != c) return false;
    ++pos_;
    return true;
  }
  bool value(unsigned depth) {
    space();
    if (pos_ == n_ || depth > 5 || count_+1 >= sizeof(tok_)/sizeof(*tok_)) return false;
    auto& t = tok_[++count_];
    unsigned id = count_;
    t.begin = uint16_t(pos_);
    char c = data_[pos_++];
    t.type = c;
    if (c == '{' || c == '[') {
      char close = c == '{' ? '}' : ']';
      if (!take(close)) {
        do {
          if (c == '{') {
            unsigned key = count_+1;
            space();
            if (pos_ == n_ || data_[pos_] != '"' || !value(depth+1)) return false;
            for (unsigned i = id+1; i < key; i = tok_[i+1].end)
              if (str(i) == str(key)) return false;
            if (!take(':')) return false;
          }
          if (!value(depth+1)) return false;
        } while (take(','));
        if (!take(close)) return false;
      }
    } else if (c == '"') {
      t.begin = uint16_t(pos_);
      while (pos_ < n_ && data_[pos_] != '"') {
        auto b = static_cast<unsigned char>(data_[pos_++]);
        if (b < 32 || b > 126 || b == '\\') return false;
      }
      if (pos_ == n_) return false;
      t.size = uint16_t(pos_++ - t.begin);
    } else if (c == '-' || (c >= '0' && c <= '9')) {
      if (c == '-') {
        if (pos_ == n_ || data_[pos_] < '0' || data_[pos_] > '9') return false;
        c = data_[pos_++];
      }
      if (c != '0') while (pos_ < n_ && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
      t.type = 'n'; t.size = uint16_t(pos_ - t.begin);
    } else {
      const char* lit = c == 't' ? "rue" : c == 'f' ? "alse" : c == 'n' ? "ull" : nullptr;
      if (!lit || n_-pos_ < strlen(lit) || memcmp(data_+pos_, lit, strlen(lit))) return false;
      pos_ += strlen(lit);
      t.type = 'l';
    }
    t.end = uint8_t(count_+1);
    return true;
  }
  const char* data_;
  size_t n_, pos_ = 0;
  unsigned count_ = 0;
  Token tok_[48]{};
};
} // namespace polyglot::usb
