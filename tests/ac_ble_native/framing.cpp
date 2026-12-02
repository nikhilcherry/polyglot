#include "app/finale_ac_ble_stream.h"
#include <cassert>
#include <string>
using Stream = finale::AcBleStream<1024,1536>;

int main() {
  Stream flow;
  char line[1025];
  size_t len = 0;
  auto write = [&](const std::string& text) {
    for (size_t at = 0; at < text.size(); at += 20)
      assert(flow.append(reinterpret_cast<const uint8_t*>(text.data()+at),
                         std::min<size_t>(20, text.size()-at)));
  };
  // UTF-8 chars can straddle two writes. The complete line must retain every byte.
  const std::string data = std::string(19,'a') + u8"°" + std::string(1003,'b');
  write(data);
  assert(!flow.take(line,len));
  write("\n");
  assert(flow.take(line,len) && std::string(line,len) == data);

  write(std::string(1025,'B')+"\n{}\n");
  assert(flow.take(line,len) && len == 0);
  assert(flow.take(line,len) && std::string(line,len) == "{}");
  write(std::string("a\0bad\n",6));
  assert(flow.take(line,len) && len == 0);

  write("1\n2\n");
  const uint8_t packet[] = {'3','\n','4','\n'};
  assert(!flow.append(packet,sizeof(packet)));
  assert(flow.take(line,len) && std::string(line,len) == "1");
  assert(flow.append(packet,sizeof(packet)));
  for (char expected : {'2','3','4'}) assert(flow.take(line,len) && len == 1 && *line == expected);

  std::string large(1536,'x'), collected;
  assert(flow.reply(large.data(),large.size()));
  assert(flow.reply("second",6));
  write("next\n");
  assert(!flow.take(line,len));
  uint8_t chunk[20];
  auto size = flow.next(chunk);
  assert(size == 20);
  flow.refused(); // no bytes queued locally, resend the same prefix
  while ((size = flow.next(chunk))) {
    collected.append(reinterpret_cast<char*>(chunk),size);
    assert(!flow.next(chunk));
    flow.confirmed();
  }
  assert(collected == large+"\nsecond\n");
  assert(flow.take(line,len) && std::string(line,len) == "next");

  write("previous");
  assert(flow.reply(large.data(),large.size()) && flow.next(chunk) == 20);
  flow.reset();
  assert(!flow.next(chunk));
  write("new\n");
  assert(flow.take(line,len) && std::string(line,len) == "new");
}
