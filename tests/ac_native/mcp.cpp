// A stdin/stdout transport for the actual board parser with a fake control callback.
#include "app/finale_ac_mcp.h"
#include <cstdio>
#include <iostream>
#include <string>

namespace {
unsigned calls = 0;
std::string last;
bool relayStatus = false;
void control(const char* command, char* result, size_t size) {
  ++calls;
  last = command;
  if (last.rfind("COOL ", 0) == 0) {
    std::snprintf(result, size, "REPEATING %.2sC", command + 5);
    return;
  }
  if (last == "REPEAT AC OFF") {
    std::snprintf(result, size, "REPEATING OFF");
    return;
  }
  if (last == "REPEAT 24" || last == "REPEAT OFF" || last == "REPEAT?") {
    std::snprintf(result,size,"%s",last == "REPEAT 24" ? "REPEATING 24C" : last == "REPEAT?" ? "ON ACK 3" : "REPEAT STOPPED");
    return;
  }
  std::snprintf(result, size, "%s", last == "STATUS" && !relayStatus ? "STATUS OFF" : "WAITING");
}
}

int main(int argc, char**) {
  finale::AcMcpSession session;
  finale::AcMcpSession::Reply reply;
  const bool sdk = argc > 1;
  std::string line;
  while (std::getline(std::cin, line)) {
    size_t size = 0;
    if (!sdk && line == "!reset") session.reset();
    else if (!sdk && line == "!nodeB") session.setBoardRole('B');
    else if (!sdk && line == "!relay") relayStatus = true;
    else if (!sdk && line == "!count") {
      std::cout << calls << ' ' << last << std::endl;
      continue;
    } else if (!sdk && line.compare(0, 6, "!done ") == 0) size = session.complete(line.c_str() + 6, reply);
    else size = session.request(line.data(), line.size(), control, reply);
    if (sdk && session.pending()) size = session.complete(last == "ON" ? "IR SENT 24C" : "IR SENT OFF", reply);
    if (size) {
      if (size > session.MAX_REPLY || reply[size]) return 1;
      std::cout.write(reply, size);
      std::cout << std::endl;
    } else if (!sdk) std::cout << '-' << std::endl;
  }
}
