#include "polyglot/serial_api.h"
#include "polyglot/serial_api_json.h"
#include <cstdarg>
#include <cstdio>

namespace polyglot {
namespace {
using usb::Json;
using usb::View;
int digit(char c, bool upper = false) {
  if (c >= '0' && c <= '9') return c - '0';
  const char first = upper ? 'A' : 'a';
  return c >= first && c < first+6 ? c-first+10 : -1;
}
bool hex(View v, size_t n) {
  if (v.size() != n) return false;
  for (char c : v) if (digit(c) < 0) return false;
  return true;
}
void copy(char* out, View v) {
  memcpy(out, v.data(), v.size()); out[v.size()] = 0;
}
bool readCode(const Json& j, unsigned id, DecodedCode& c) {
  if (j.type(id) != '{' || j.children(id) != 6) return false;
  View proto = j.str(j.field("proto", id)), value = j.str(j.field("value", id));
  int bits = j.integer(j.field("bits", id));
  if (proto.empty() || proto.size() > MAX_PROTO_LEN || bits < 1 || bits > 64 ||
      value.size() != size_t(2+(bits+3)/4) || value.substr(0,2) != "0x") return false;
  copy(c.proto, proto); c.bits = uint8_t(bits);
  for (char ch : value.substr(2)) {
    int nibble = digit(ch, true);
    if (nibble < 0) return false;
    c.value = (c.value << 4) | uint64_t(nibble);
  }
  return codeValid(c);
}
enum class Op { Hello, List, Start, Stop, Code, Begin, Frame, Commit, Rule, Delete, Clear, Action, AcStatus };
struct Spec { Op op; const char* name; const char* keys[3]; };
constexpr Spec specs[] = {
  {Op::Hello,"hello",{}}, {Op::List,"list",{}}, {Op::Start,"experiment_start",{"experiment"}},
  {Op::Stop,"experiment_stop",{"experiment"}}, {Op::Code,"code_put",{"slot","code"}},
  {Op::Begin,"matcher_begin",{"slot","length","sha256"}}, {Op::Frame,"matcher_frame",{"upload","offset","data"}},
  {Op::Commit,"matcher_commit",{"upload"}}, {Op::Rule,"rule_put",{"rule"}}, {Op::Delete,"rule_del",{"id"}},
  {Op::Clear,"rules_clear",{}}, {Op::Action,"action_run",{"action"}},
  {Op::AcStatus,"ac_status",{}}
};
const char* experimentError(ExperimentResult r) {
  if (r == ExperimentResult::Busy || r == ExperimentResult::Pending) return "busy";
  if (r == ExperimentResult::BadId) return "bad_request";
  return "unavailable";
}
const char* boolean(bool v) { return v ? "true" : "false"; }
} // namespace

void SerialApi::feed(char byte, uint64_t nowUs) {
  if (!accepting()) return;
  if (byte != '\n') {
    if (!discard_) {
      if (used_ < 512 || (used_ == 512 && byte == '\r')) line_[used_++] = byte;
      else discard_ = true;
    }
    return;
  }
  req_ = 0; requestSession_[0] = 0;
  through_ = UINT32_MAX;
  if (discard_) error("line_too_long");
  else {
    if (used_ && line_[used_-1] == '\r') --used_;
    line_[used_] = 0;
    tick(nowUs);
    dispatch(nowUs);
  }
  used_ = 0; discard_ = false;
}
void SerialApi::consumeReply() {
  size_ = 0; exceeded_ = false; lossAt_ = 0; through_ = UINT32_MAX;
}
void SerialApi::disconnect() {
  if (writing_) abandoned_ = true;
  consumeReply();
  used_ = 0; discard_ = false; stopping_ = false;
  seenCount_ = 0; session_[0] = 0; upload_.id[0] = 0;
}
const char* SerialApi::remember(uint32_t id) {
  size_t at = 0;
  while (at < seenCount_ && seen_[at].hi < id) ++at;
  if (at < seenCount_ && seen_[at].lo <= id) return "bad_request";
  const bool left = at && seen_[at-1].hi+1 == id;
  const bool right = at < seenCount_ && seen_[at].lo == id+1;
  if (left && right) {
    seen_[at-1].hi = seen_[at].hi;
    memmove(seen_+at,seen_+at+1,(--seenCount_-at)*sizeof(Range));
  } else if (left) seen_[at-1].hi = id;
  else if (right) seen_[at].lo = id;
  else {
    if (seenCount_ == sizeof(seen_)/sizeof(Range)) return "full";
    memmove(seen_+at+1,seen_+at,(seenCount_-at)*sizeof(Range));
    seen_[at] = {id,id}; ++seenCount_;
  }
  return nullptr;
}
void SerialApi::add(const char* fmt, ...) {
  if (exceeded_) return;
  va_list args;
  va_start(args,fmt);
  int n = vsnprintf(reply_+size_, sizeof(reply_)-size_, fmt, args);
  va_end(args);
  if (n < 0 || size_t(n) >= sizeof(reply_)-size_) exceeded_ = true;
  else size_ += size_t(n);
}
void SerialApi::error(const char* code) {
  consumeReply();
  if (req_ && requestSession_[0])
    add("{\"ev\":\"reply\",\"session\":\"%s\",\"req\":%u,\"ok\":false,\"error\":\"%s\"}\n",
        requestSession_, unsigned(req_), code);
  else add("{\"ev\":\"error\",\"error\":\"%s\"}\n",code);
}
void SerialApi::startReply() {
  size_ = 0; exceeded_ = false;
  add("{\"ev\":\"reply\",\"session\":\"%s\",\"req\":%u,\"ok\":true", requestSession_,unsigned(req_));
}
void SerialApi::finish() {
  add("}\n");
  if (exceeded_) error("store_error");
}
void SerialApi::writeCode(const DecodedCode& c) {
  add("{\"proto\":\"%s\",\"bits\":%u,\"value\":\"0x%0*llX\"}",c.proto,unsigned(c.bits),
      int((c.bits+3)/4),static_cast<unsigned long long>(c.value));
}
void SerialApi::writeRule(const uint8_t* r) {
  add("[%u,%u,%u,%u,%u,%u]",unsigned(r[0]),unsigned(r[1]),unsigned(r[2]),unsigned(r[3]),
      unsigned(r[4]),unsigned(r[5]));
}
void SerialApi::writeHealth() {
  add(",\"generation\":%u,\"store_state\":\"%s\",\"execution_enabled\":%s",unsigned(store_.generation()),
      store_.stateName(),boolean(store_.healthy() && services_.executionAllowed()));
}
void SerialApi::writeFence(const Fence& f) {
  through_ = f.seq;
  fenceLossCount_ = capture_.lossEvents();
  add(",\"boot\":\"%s\",\"seq\":%u,\"now_ms\":%llu,\"receiver_idle\":%s,\"capture_loss\":",
      boot_,unsigned(f.seq),static_cast<unsigned long long>(f.nowMs),boolean(f.receiverIdle));
  lossAt_ = f.captureLoss ? 0 : size_;
  add("%s",boolean(f.captureLoss));
}
void SerialApi::refreshReplyHealth() {
  if (size_ && lossAt_ && (capture_.captureLoss() || capture_.lossEvents() != fenceLossCount_)) {
    memcpy(reply_+lossAt_, "true ", 5);
    lossAt_ = 0;
  }
}
void SerialApi::stop(uint64_t nowUs) {
  Fence f;
  auto result = nowUs-stopSince_ >= 7000000 ? capture_.abortExperiment(stopId_,nowUs,f)
                                            : capture_.stopExperiment(stopId_,nowUs,f);
  if (result == ExperimentResult::Pending) return;
  stopping_ = false;
  if (result != ExperimentResult::Ok) return error(experimentError(result));
  startReply(); writeFence(f); finish();
}
const char* StoreMutation::perform(Store& store) const {
  switch (kind) {
    case Code: return store.putCode(slot, code);
    case Matcher: return store.putMatcher(slot, bytes, length);
    case Rule: return store.putRule(rule);
    case Delete: return store.deleteRule(slot);
    case Clear: return store.clearRules();
    case Reserve: return store.reserveIds() ? nullptr : "store_error";
  }
  return "store_error";
}

void SerialApi::write(const StoreMutation& mutation) {
  capture_.noteUnavailable();
  mutation_ = mutation;
  if (!executor_) return writeDone(mutation_.perform(store_));
  consumeReply();
  if (auto failure = executor_->start(mutation_)) return error(failure);
  writing_ = true;
}

void SerialApi::writeDone(const char* failure) {
  writing_ = false;
  capture_.noteUnavailable();
  if (abandoned_) {
    abandoned_ = false;
    return;
  }
  if (failure) return error(failure);
  startReply();
  switch (mutation_.kind) {
    case StoreMutation::Code:
      add(",\"slot\":%u,\"code\":", unsigned(mutation_.slot));
      writeCode(*store_.triggers().codes[mutation_.slot - 1]);
      break;
    case StoreMutation::Matcher:
      add(",\"slot\":%u,\"sha256\":\"%s\"", unsigned(mutation_.slot), store_.digest(mutation_.slot));
      break;
    case StoreMutation::Rule:
      add(",\"rule\":");
      writeRule(store_.rule(mutation_.rule[1]));
      break;
    case StoreMutation::Delete: add(",\"id\":%u", unsigned(mutation_.slot)); break;
    case StoreMutation::Clear: add(",\"rules\":[]"); break;
    case StoreMutation::Reserve: return error("bad_request");
  }
  finish();
}

void SerialApi::tick(uint64_t nowUs) {
  if (writing_) {
    const char* failure = nullptr;
    if (executor_->finished(failure)) writeDone(failure);
    return;
  }
  if (uploadActive() && nowUs-upload_.lastUs >= 5000000) upload_.id[0] = 0;
  if (stopping_) stop(nowUs);
}

void SerialApi::dispatch(uint64_t nowUs) {
  Json j(line_,used_);
  if (!j.parse()) return error("bad_json");
  int req = j.integer(j.field("req"));
  if (req > 0) req_ = uint32_t(req);
  View sess = j.str(j.field("session"));
  if (hex(sess,32)) copy(requestSession_,sess);
  if (!req_ || !requestSession_[0]) return error("bad_request");
  View name = j.str(j.field("op"));
  const Spec* spec = nullptr;
  for (const auto& s : specs) if (name == s.name) spec = &s;
  if (!spec) return error("unknown_op");
  unsigned fields = 3;
  for (auto key : spec->keys) {
    if (!key) break;
    if (!j.field(key)) return error("bad_request");
    ++fields;
  }
  if (j.children(1) != fields*2) return error("bad_request");
  Op op = spec->op;
  if (op == Op::Hello && sess != session_) {
    upload_.id[0] = 0; seenCount_ = 0; copy(session_,sess);
  }
  if (sess != session_) return error("bad_request");
  if (auto err = remember(req_)) return error(err);
  if (capture_.experimentActive() && op != Op::Hello && op != Op::List && op != Op::Stop && op != Op::AcStatus)
    return error("busy");
  if (op != Op::Hello && op != Op::List && op != Op::Stop && op != Op::AcStatus && services_.actionBusy())
    return error("busy");
  if (op != Op::Hello && op != Op::List && op != Op::Start && op != Op::Stop &&
      op != Op::AcStatus && !store_.healthy())
    return error("store_error");
  auto str = [&j](View k) { return j.str(j.field(k)); };
  auto num = [&j](View k) { return j.integer(j.field(k)); };
  startReply();
  switch (op) {
    case Op::Hello: {
      Fence f = capture_.fence(nowUs);
      store_.verifyPublished();
      through_ = f.seq;
      add(",\"version\":1,\"node\":\"A\",\"boot\":\"%s\",\"seq\":%u,\"simulated\":%s,"
          "\"build\":\"%s\",\"capture_idle_us\":%u,\"capture_capable\":%s",
          boot_,unsigned(f.seq),boolean(simulated_),store_.destination()==1 ? "one-node" : "two-node",
          unsigned(CAPTURE_IDLE_US),boolean(capture_.capable()));
      writeHealth();
      break;
    }
    case Op::List: {
      // Take the receiver snapshot at the request time, before flash readback.
      writeFence(capture_.fence(nowUs));
      store_.verifyPublished();
      writeHealth();
      if (capture_.experimentActive()) add(",\"experiment\":\"%s\"",capture_.experimentId());
      else add(",\"experiment\":null");
      add(",\"codes\":[");
      auto t = store_.triggers();
      bool comma = false;
      for (unsigned i = 0; i < EXACT_SLOTS; ++i) if (t.codes[i]) {
        add("%s{\"slot\":%u,\"code\":",comma?",":"",i+1); writeCode(*t.codes[i]); add("}"); comma=true;
      }
      add("],\"matchers\":[");
      comma = false;
      for (unsigned i=33; i<=36; ++i) if (auto sha = store_.digest(i)) {
        add("%s{\"slot\":%u,\"sha256\":\"%s\"}",comma?",":"",i,sha); comma=true;
      }
      add("],\"rules\":[");
      comma = false;
      for (unsigned i=1; i<=32; ++i) if (auto r = store_.rule(i)) {
        if (comma) add(",");
        writeRule(r); comma=true;
      }
      add("]");
      break;
    }
    case Op::Start: {
      if (uploadActive()) return error("busy");
      if (!hex(str("experiment"),32)) return error("bad_request");
      char id[33]; copy(id,str("experiment"));
      Fence f;
      auto result = capture_.startExperiment(id,nowUs,f);
      if (result != ExperimentResult::Ok) return error(experimentError(result));
      writeFence(f);
      break;
    }
    case Op::Stop: {
      if (!hex(str("experiment"),32)) return error("bad_request");
      copy(stopId_,str("experiment"));
      size_ = 0; stopping_ = true; stopSince_ = nowUs; stop(nowUs);
      return;
    }
    case Op::Code: {
      int slot = num("slot");
      if (slot < 1 || slot > 32) return error("bad_slot");
      StoreMutation m{StoreMutation::Code};
      m.slot = uint8_t(slot);
      if (!readCode(j,j.field("code"),m.code)) return error("bad_code");
      return write(m);
    }
    case Op::Begin: {
      if (uploadActive()) return error("busy");
      int slot = num("slot"), length = num("length");
      if (slot < 33 || slot > 36) return error("bad_slot");
      if (length < 1 || length > int(MAX_MATCHER_BYTES)) return error("bad_length");
      if (!hex(str("sha256"),64)) return error("bad_checksum");
      if (store_.referenced(slot)) return error("in_use");
      upload_.slot = uint8_t(slot); upload_.length = size_t(length); upload_.offset = 0;
      upload_.lastUs = nowUs; copy(upload_.sha,str("sha256"));
      services_.nonce(upload_.id);
      if (upload_.id[32] || !hex(View(upload_.id,32),32)) { upload_.id[0] = 0; return error("unavailable"); }
      add(",\"upload\":\"%s\"",upload_.id);
      break;
    }
    case Op::Frame: {
      if (!uploadActive() || str("upload") != upload_.id) return error("bad_request");
      View data = str("data");
      const size_t n = data.size()/2;
      if (num("offset") != int(upload_.offset)) { upload_.id[0] = 0; return error("bad_offset"); }
      if (!n || n > 176 || n+upload_.offset > upload_.length || !hex(data,2*n)) {
        upload_.id[0] = 0; return error("bad_length");
      }
      for (size_t i=0; i<n; ++i) upload_.bytes[upload_.offset++] = uint8_t(digit(data[2*i])*16+digit(data[2*i+1]));
      upload_.lastUs = nowUs;
      add(",\"next\":%u",unsigned(upload_.offset));
      break;
    }
    case Op::Commit: {
      if (!uploadActive() || str("upload") != upload_.id) return error("bad_request");
      upload_.id[0] = 0;
      if (upload_.offset != upload_.length) return error("bad_length");
      char sha[65];
      if (!matcherDigest(upload_.bytes,upload_.length,sha) || strcmp(sha,upload_.sha)) return error("bad_checksum");
      StoreMutation m{StoreMutation::Matcher};
      m.slot = upload_.slot;
      m.bytes = upload_.bytes;
      m.length = upload_.length;
      return write(m);
    }
    case Op::Rule: {
      unsigned id = j.field("rule");
      if (j.type(id) != '[' || j.children(id) != 6) return error("bad_rule");
      StoreMutation m{StoreMutation::Rule};
      for (int i=0; i<6; ++i) {
        int v = j.integer(id+i+1);
        if (v < 0 || v > 255) return error("bad_rule");
        m.rule[i] = uint8_t(v);
      }
      return write(m);
    }
    case Op::Delete: {
      int id = num("id");
      if (id < 1 || id > 32) return error("bad_rule");
      StoreMutation m{StoreMutation::Delete};
      m.slot = uint8_t(id);
      return write(m);
    }
    case Op::Clear:
      upload_.id[0] = 0;
      return write(StoreMutation{StoreMutation::Clear});
    case Op::Action: {
      int action = num("action");
      if (action != 240 && action != 241) return error("bad_request");
      if (!services_.executionAllowed()) return error("unavailable");
      uint64_t id = 0;
      if (auto err = services_.submit(uint8_t(action),id)) return error(err);
      add(",\"request_id\":\"%016llx\"",static_cast<unsigned long long>(id));
      break;
    }
    case Op::AcStatus: {
      const AcMonitor* ac = services_.acMonitor();
      if (!ac) return error("unavailable");
      add(",\"captures\":%u,\"last_count\":%u",unsigned(ac->captures),unsigned(ac->lastCount));
      if (ac->seen) add(",\"seen\":\"0x%06X\"",unsigned(ac->seenState));
      else add(",\"seen\":null");
      break;
    }
  }
  finish();
}
} // namespace polyglot
