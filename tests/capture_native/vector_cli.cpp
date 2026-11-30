// Runs the real firmware framing and matcher code on vectors from test_capture_native.py.
// Input, one command per line:
//   P <4 windows> <parts> then for each part: <bits> <header> <stop> <2 windows>
//   F <overflow> <count> <timings...>       frame with the last profile
//   M <hex>                                 parse a matcher
//   T <overflow> <count> <timings...>       match with the last matcher
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "polyglot/matcher.h"
#include "polyglot/capture_decode.h"

using namespace polyglot;

namespace {

Window readWindow(std::istream& in) {
  Window w;
  in >> w.lo >> w.hi;
  return w;
}

std::vector<uint32_t> readTimings(std::istream& in, bool& overflow) {
  size_t count = 0;
  in >> overflow >> count;
  std::vector<uint32_t> timings(count);
  for (uint32_t& t : timings) in >> t;
  return timings;
}

}  // namespace

int main() {
  static Matcher matcher;
  Profile profile;
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream in(line);
    char op = 0;
    in >> op;
    if (op == 'P') {
      profile = Profile{};
      profile.mark = readWindow(in);
      profile.zero = readWindow(in);
      profile.one = readWindow(in);
      profile.gap = readWindow(in);
      unsigned parts = 0;
      in >> parts;
      if (parts > MAX_PARTS) return 2;
      profile.partCount = static_cast<uint8_t>(parts);
      for (unsigned i = 0; i < parts; ++i) {
        PartSpec& p = profile.parts[i];
        in >> p.bits >> p.header >> p.stop;
        p.headerMark = readWindow(in);
        p.headerSpace = readWindow(in);
      }
      std::cout << (profileValid(profile) ? "valid" : "invalid") << "\n";
    } else if (op == 'F') {
      bool overflow = false;
      const std::vector<uint32_t> t = readTimings(in, overflow);
      FramedBits bits;
      if (!frame(t.data(), t.size(), overflow, profile, bits)) {
        std::cout << "rejected\n";
        continue;
      }
      size_t at = 0;
      for (size_t i = 0; i < bits.partCount; ++i) {
        if (i > 0) std::cout << " ";
        for (size_t b = 0; b < bits.partBits[i]; ++b, ++at) {
          std::cout << ((bits.data[at / 8] >> (7 - at % 8)) & 1);
        }
      }
      std::cout << "\n";
    } else if (op == 'M') {
      std::string hex;
      in >> hex;
      std::vector<uint8_t> data;
      for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        data.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
      }
      if (!parseMatcher(data.data(), data.size(), matcher)) {
        std::cout << "rejected\n";
        continue;
      }
      std::cout << "rows";
      for (size_t i = 0; i < matcher.rowCount; ++i) std::cout << " " << matcher.temperatures[i];
      std::cout << "\n";
    } else if (op == 'D') {
      bool overflow = false;
      const auto t = readTimings(in, overflow);
      const auto result = decodeExact(t.data(), t.size(), overflow);
      if (result.kind == DecodeKind::Code)
        std::cout << result.code.proto << " " << unsigned(result.code.bits) << " " << result.code.value << "\n";
      else std::cout << "none\n";
    } else if (op == 'T') {
      bool overflow = false;
      const std::vector<uint32_t> t = readTimings(in, overflow);
      int16_t temperature = 0;
      if (matchTemperature(matcher, t.data(), t.size(), overflow, temperature)) {
        std::cout << temperature << "\n";
      } else {
        std::cout << "none\n";
      }
    } else {
      return 2;
    }
    if (in.fail()) return 2;
  }
  return 0;
}
