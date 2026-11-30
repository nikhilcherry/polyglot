#include "polyglot/store.h"
#include "polyglot/serial_api.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

using namespace polyglot;

class Flash : public StoreFlash {
 public:
  std::array<uint8_t,SIZE> bytes;
  int step = -1, cut = 0;
  bool partial = false;
  bool failAfterProgram = false, unreadable = false;
  Flash() { bytes.fill(255); }
  bool read(size_t o, void* data, size_t n) override {
    assert(o <= SIZE && n <= SIZE-o);
    if (unreadable) return false;
    memcpy(data,bytes.data()+o,n);
    return true;
  }
  bool program(size_t o, const void* data, size_t n) override {
    const auto* p = static_cast<const uint8_t*>(data);
    assert(o <= SIZE && n <= SIZE-o);
    bool stop = ++step == cut;
    size_t written = stop ? (partial ? n/2 : 0) : n;
    for (size_t i=0; i<written; ++i) {
      assert((bytes[o+i] & p[i]) == p[i]);
      bytes[o+i] = p[i];
    }
    if (failAfterProgram) unreadable = true;
    return !stop;
  }
  bool erase(size_t o, size_t n) override {
    assert(o % 4096 == 0 && n % 4096 == 0 && o <= SIZE && n <= SIZE-o);
    bool stop = ++step == cut;
    memset(bytes.data()+o,255,stop ? (partial ? n/2 : 0) : n);
    return !stop;
  }
  void noCuts() { step = 0; cut = -1; }
};

class Edges final : public EdgeSource {
 public:
  bool idle = true;
  bool pop(Edge&) override { return false; }
  EdgeStatus status() override {
    EdgeStatus s;
    s.stable = idle; s.hardwareValid = true;
    return s;
  }
};
class TestServices final : public SerialServices {
 public:
  bool actionBusy() const override { return false; }
  const char* submit(uint8_t,uint64_t&) override { return "unavailable"; }
  void nonce(char out[33]) override { strcpy(out,"11111111111111111111111111111111"); }
};
void checkFences(Store& store) {
  Edges edges;
  CaptureEngine capture(edges);
  capture.begin(0,true);
  TestServices services;
  SerialApi api(store,capture,services,"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
  unsigned req=0;
  auto command = [&](const char* fields,uint64_t t) {
    api.consumeReply();
    std::string line = "{\"session\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"req\":"+std::to_string(++req)+","+fields+"}\n";
    for (char c : line) api.feed(c,t);
  };
  command("\"op\":\"hello\"",0);
  assert(strstr(api.reply(),"\"ok\":true"));
  command("\"op\":\"matcher_begin\",\"slot\":33,\"length\":4,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"",1000);
  assert(api.uploadActive());
  api.tick(5000999); assert(api.uploadActive());
  api.tick(5001000); assert(!api.uploadActive());
  command("\"op\":\"experiment_start\",\"experiment\":\"cccccccccccccccccccccccccccccccc\"",5002000);
  assert(capture.experimentActive() && strstr(api.reply(),"\"capture_loss\":false"));
  capture.noteUnavailable();
  api.refreshReplyHealth();
  assert(strstr(api.reply(),"\"capture_loss\":true"));
  edges.idle=false;
  command("\"op\":\"experiment_stop\",\"experiment\":\"cccccccccccccccccccccccccccccccc\"",5003000);
  assert(!api.accepting() && !api.reply());
  api.tick(12003000);
  assert(!capture.experimentActive() && strstr(api.reply(),"\"capture_loss\":true"));
}

void checkFenceDuringFlashRead() {
  Edges edges;
  struct DelayedRead final : Flash {
    explicit DelayedRead(Edges& source) : source(source) {}
    bool read(size_t o, void* value, size_t n) override {
      if (newEdgeOnRead) source.idle = false;
      return Flash::read(o, value, n);
    }
    Edges& source;
    bool newEdgeOnRead = false;
  } flash(edges);
  flash.noCuts();
  Store store(flash, 2);
  assert(store.provision(42));
  CaptureEngine capture(edges);
  capture.begin(0, true);
  TestServices services;
  SerialApi api(store, capture, services, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
  auto send = [&](unsigned req, const char* op) {
    std::string line = "{\"session\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"req\":" +
        std::to_string(req) + ",\"op\":\"" + op + "\"}\n";
    for (char c : line) api.feed(c, 100000);
  };
  send(1, "hello");
  api.consumeReply();
  flash.newEdgeOnRead = true;
  send(2, "list");
  assert(!edges.idle);
  // The receiver was idle when the supplied 100 ms timestamp was sampled.
  // An edge arriving during persisted readback belongs after that snapshot.
  assert(strstr(api.reply(), "\"now_ms\":100,\"receiver_idle\":true"));
  assert(!capture.fence(101000).receiverIdle);
}

void checkDeferredWrite() {
  struct Worker final : StoreExecutor {
    StoreMutation change{StoreMutation::Clear};
    bool ready = false;
    const char* failure = nullptr;
    const char* start(const StoreMutation& m) override { change = m; return nullptr; }
    bool finished(const char*& error) override { error = failure; return ready; }
  } worker;
  Flash flash;
  flash.noCuts();
  Store store(flash, 2);
  assert(store.provision(42));
  Edges edges;
  CaptureEngine capture(edges);
  capture.begin(0, true);
  TestServices services;
  SerialApi api(store, capture, services, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", true, &worker);
  auto command = [&](unsigned id, const std::string& fields) {
    std::string line = "{\"session\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"req\":" +
        std::to_string(id) + "," + fields + "}\n";
    for (char c : line) api.feed(c, 0);
  };
  constexpr char put[] = "\"op\":\"code_put\",\"slot\":1,\"code\":{\"proto\":\"SONY\",\"bits\":12,\"value\":\"0xA90\"}";
  command(1, "\"op\":\"hello\"");
  api.consumeReply();
  command(2, put);
  assert(!api.accepting() && !api.reply() && !store.triggers().codes[0]);
  for (unsigned i = 0; i < 100; ++i) api.tick(i);
  assert(!api.reply());
  worker.failure = worker.change.perform(store);
  worker.ready = true;
  api.tick(100);
  assert(api.reply() && strstr(api.reply(), "\"req\":2") && strstr(api.reply(), "0xA90"));
  api.consumeReply();
  worker.ready = false;
  command(3, "\"op\":\"rules_clear\"");
  api.disconnect();
  assert(!api.accepting() && !api.reply());
  worker.failure = worker.change.perform(store);
  worker.ready = true;
  api.tick(200);
  assert(api.accepting() && !api.reply());
  command(1, "\"op\":\"hello\"");
  assert(strstr(api.reply(), "\"ok\":true"));
}

int main() {
  checkFenceDuringFlashRead();
  checkDeferredWrite();
  Flash base;
  base.noCuts();
  Store store(base,2);
  assert(!store.boot() && !strcmp(store.stateName(),"unprovisioned"));
  assert(!store.provision(0));
  assert(store.provision(19));
  checkFences(store);
  assert(!store.provision(20) && store.boot());
  DecodedCode code{"SONY",12,0xa90};
  assert(!store.putCode(1,code));
  uint8_t rule[] = {1,1,1,2,240,1};
  assert(!store.putRule(rule));
  auto initial = base.bytes;
  // Erase, bank header, bank payload, mirrored journal bodies, then two
  // one-bit publication writes. A cut at either side of each call can only
  // produce the complete old or complete new generation, including rules.
  for (int cut=1; cut<=7; ++cut) for (bool partial : {false,true}) {
    base.bytes = initial;
    Store first(base,2);
    assert(first.boot());
    base.step=0; base.cut=cut; base.partial=partial;
    assert(!strcmp(first.clearRules(),"store_error"));
    assert(!first.healthy() && !first.ruleAction(1));
    base.noCuts();
    Store restarted(base,2);
    assert(restarted.boot());
    bool published = cut == 7 || (cut == 6 && partial);
    assert((restarted.ruleAction(1) == 240) == !published);
    assert(restarted.generation() == (published ? 4u : 3u));
    assert(sameCode(*restarted.triggers().codes[0],code));
    assert(!restarted.clearRules());
    assert(!restarted.ruleAction(1));
  }
  // Each committed bank/header/record corruption disables action permanently,
  // including when the other bank still contains a complete matching rule.
  base.bytes = initial;
  assert(store.boot() && !store.clearRules());
  auto cleared = base.bytes;
  for (size_t at : {size_t(16384),size_t(16384+24),size_t(32768+3*32+8),
                    size_t(49152+3*32+16),size_t(65536+4),size_t(98304+20)}) {
    base.bytes = cleared;
    base.bytes[at] ^= 1;
    Store s(base,2);
    assert(!s.boot() && !strcmp(s.stateName(),"corrupt"));
    assert(!s.triggers().codes[0] && !s.ruleAction(1) && !s.reserveIds());
    assert(!s.provision(52));
  }
  base.bytes = initial;
  Store wrongBuild(base,1);
  assert(!wrongBuild.boot() && !wrongBuild.ruleAction(1));
  // Reserve, consume a single ID, reboot and burn the remaining 63. Atomic B
  // high-water persistence never permits an acknowledged old action on reboot.
  assert(store.boot() && store.reserveIds());
  uint64_t id=0;
  assert(store.nextId(id) && id == (uint64_t(19)<<32 | 1));
  Store reboot(base,2);
  assert(reboot.boot() && !reboot.nextId(id));
  assert(reboot.reserveIds() && reboot.nextId(id) && uint32_t(id)==65);
  assert(reboot.saveHighWater(id) && !reboot.saveHighWater(id));
  assert(!reboot.saveHighWater(id+(uint64_t(1)<<32)) && !reboot.saveHighWater(id+65537));
  assert(!reboot.clearRules() && reboot.boot() && reboot.highWater()==65);
  auto allocImage=base.bytes;
  for (int cut=1; cut<=4; ++cut) for (bool partial : {false,true}) {
    base.bytes = allocImage; base.noCuts();
    assert(reboot.boot());
    base.step=0; base.cut=cut; base.partial=partial;
    assert(!reboot.saveHighWater(id+1));
    base.noCuts();
    assert(reboot.boot());
    bool published = cut == 4 || (cut == 3 && partial);
    assert(reboot.highWater() == (published ? 66u : 65u));
    assert(!reboot.saveHighWater(id));
  }

  base.bytes=initial; base.noCuts();
  assert(store.boot());
  while (store.generation()<512) {
    if (store.ruleAction(1)) assert(!store.clearRules());
    else assert(!store.putRule(rule));
  }
  assert(!store.ruleAction(1));
  assert(!strcmp(store.putRule(rule),"full"));
  assert(store.healthy() && !store.ruleAction(1) && store.boot() && store.generation()==512);
  base.bytes = initial;
  assert(store.boot());
  base.failAfterProgram = true;
  assert(!strcmp(store.clearRules(),"store_error") && !store.healthy());
  base.unreadable = false; base.failAfterProgram = false;
  assert(store.boot() && store.ruleAction(1) == 240);
  for (uint32_t i=1; i<=1023; ++i) assert(store.saveHighWater((uint64_t(19)<<32)|i));
  assert(!store.saveHighWater((uint64_t(19)<<32)|1024));
  assert(store.boot() && store.highWater()==1023);
  std::cout << "14 snapshot cuts, 8 allocator cuts, 6 corruptions, read failure, reboot and both capacity limits passed\n";
}
