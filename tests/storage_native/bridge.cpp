// Host fixture for Python integration. USB input uses the production parser.
// --observe starts a separate, USB-free process reading a physical timing
// vector from stdin, exercising offline matching against the file-backed store.
#include "file_flash.h"
#include "polyglot/serial_api.h"
#include <chrono>
#include <iostream>
#include <random>
#include <string>
#include <poll.h>

using namespace polyglot;
struct Idle final : EdgeSource {
  bool pop(Edge&) override { return false; }
  EdgeStatus status() override {
    EdgeStatus s;
    s.stable = s.hardwareValid = true;
    return s;
  }
};
class Services final : public SerialServices {
 public:
  explicit Services(Store& store) : store_(store) {}
  bool actionBusy() const override { return false; }
  const char* submit(uint8_t, uint64_t& id) override {
    return store_.nextId(id) ? nullptr : "unavailable";
  }
  void nonce(char out[33]) override {
    constexpr char digits[] = "0123456789abcdef";
    for (int i=0; i<32; ++i) out[i] = digits[random_() & 15];
    out[32] = 0;
  }
 private:
  Store& store_;
  std::random_device random_;
};

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  bool provision = false, observe = false;
  uint8_t dest = 2;
  for (int i=2; i<argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--provision") provision = true;
    else if (arg == "--one-node") dest = 1;
    else if (arg == "--observe") observe = true;
    else return 2;
  }
  FileFlash flash(argv[1]);
  if (!flash.ready) return 3;
  Store store(flash,dest);
  store.boot();
  if (provision && !store.provision(0x53494d31)) return 4; // explicit test fixture epoch
  if (observe) {
    Capture c{};
    uint64_t us;
    while (std::cin >> us) {
      if (!us || us > UINT32_MAX || c.count == MAX_TIMINGS) return 5;
      c.timings[c.count++] = uint32_t(us);
    }
    if (!std::cin.eof() || !c.count || !store.healthy()) return 5;
    c.startMs = 701; c.endMs = 1000;
    PressGate gate;
    gate.begin(0);
    gate.observe(analyse(c,store.triggers()));
    RuleRef refs[32];
    auto count = store.ruleRefs(refs);
    auto id = gate.poll(c.endMs+700,true,store.generation(),refs,count);
    std::cout << unsigned(id) << " " << unsigned(store.ruleAction(id)) << "\n";
    return 0;
  }
  Idle edges;
  CaptureEngine capture(edges);
  Services services(store);
  char boot[33]; services.nonce(boot);
  SerialApi api(store,capture,services,boot,true);
  const auto start = std::chrono::steady_clock::now();
  capture.begin(0,true);
  for (;;) {
    const auto elapsed = std::chrono::steady_clock::now()-start;
    uint64_t now = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
    capture.poll(now); api.tick(now);
    if (store.healthy() && !capture.experimentActive() && !api.uploadActive() && !store.idsAvailable())
      store.reserveIds();
    if (api.reply()) {
      api.refreshReplyHealth();
      std::cout.write(api.reply(),api.replySize()); std::cout.flush();
      api.consumeReply();
    }
    struct pollfd input{STDIN_FILENO,POLLIN,0};
    int ready = poll(&input,1,20);
    if (ready < 0) return 6;
    if (!ready || !api.accepting()) continue;
    char byte;
    ssize_t n = read(STDIN_FILENO,&byte,1);
    if (!n) break;
    if (n < 0) return 6;
    api.feed(byte,now);
  }
  return 0;
}
