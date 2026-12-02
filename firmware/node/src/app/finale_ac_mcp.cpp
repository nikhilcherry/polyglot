#if defined(POLYGLOT_AC_REMOTE)
#include "app/finale_ac_mcp.h"
#include "app/finale_ac_repeat_settings.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <cJSON.h>

namespace finale {
namespace {
using Reply = AcMcpSession::Reply;
using Document = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
constexpr char tools[] = R"({"tools":[{"name":"ac_turn_on","description":"Send the Coolix AC power-on command.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},{"name":"ac_turn_off","description":"Send the Coolix AC power-off command.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},{"name":"ac_status","description":"Read the last AC command recorded by Node B.","inputSchema":{"type":"object","properties":{},"additionalProperties":false},"annotations":{"readOnlyHint":true}}]})";

constexpr char repeatTools[] = R"(,{"name":"ac_configure_repeat","description":"Set cooling and repeat intervals on B for Node A.","inputSchema":{"type":"object","properties":{"temperature_c":{"type":"integer","minimum":17,"maximum":30},"ir_interval_ms":{"type":"integer","minimum":1,"maximum":2147483647},"radio_interval_ms":{"type":"integer","minimum":1,"maximum":2147483647}},"required":["temperature_c","ir_interval_ms","radio_interval_ms"],"additionalProperties":false}},{"name":"ac_repeat_cool_24","description":"Start repeating the COOL 24 LoRa message from B to A.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},{"name":"ac_repeat_off","description":"Repeat the AC power-off command from B over LoRa to Node A's emitter, once per second.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},{"name":"ac_stop_repeat","description":"Stop B's repeating LoRa message.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},{"name":"ac_repeat_status","description":"Read B's repeat state and count of acknowledgments from A.","inputSchema":{"type":"object","properties":{},"additionalProperties":false},"annotations":{"readOnlyHint":true}})";

const cJSON* field(const cJSON* object, const char* key) {
  return cJSON_GetObjectItemCaseSensitive(object, key);
}
bool equals(const cJSON* value, const char* text) {
  return cJSON_IsString(value) && std::strcmp(value->valuestring, text) == 0;
}
bool readInterval(const cJSON* value, uint32_t& out) {
  if (!cJSON_IsNumber(value)) return false;
  const double n = value->valuedouble;
  if (!std::isfinite(n) || n < 1 || n > AcRepeatSettings::maxInterval || std::trunc(n) != n) return false;
  out = static_cast<uint32_t>(n);
  return true;
}
bool digit(char c) { return c >= '0' && c <= '9'; }

bool unicodeUnit(const char* s, size_t remaining, unsigned& value) {
  if (remaining < 4) return false;
  value = 0;
  for (size_t i = 0; i < 4; ++i) {
    const char c = s[i];
    value *= 16;
    if (digit(c)) value += c - '0';
    else if (c >= 'a' && c <= 'f') value += c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') value += c - 'A' + 10;
    else return false;
  }
  return true;
}

// Reject NUL (cJSON string terminator) and lone UTF-16 surrogates.
bool escapeValid(const char* s, size_t n, size_t& i) {
  if (++i == n || s[i] == 0) return false;
  if (s[i] != 'u') return std::strchr("\"\\/bfnrt", s[i]) != nullptr;
  unsigned first;
  if (!unicodeUnit(s+i+1, n-i-1, first) || first == 0) return false;
  i += 4;
  if (first < 0xD800 || first > 0xDFFF) return true;
  if (first > 0xDBFF || n-i-1 < 6 || s[i+1] != '\\' || s[i+2] != 'u') return false;
  unsigned second;
  if (!unicodeUnit(s+i+3, n-i-3, second) || second < 0xDC00 || second > 0xDFFF) return false;
  i += 6;
  return true;
}

// cJSON accepts a wider numeric grammar and stores decoded strings as C strings.
// Check a bounded UTF-8 frame before letting cJSON allocate its object tree.
bool frameValid(const char* s, size_t n) {
  if (!s || !n || n > AcMcpSession::MAX_REQUEST) return false;
  unsigned depth = 0, separators = 0;
  bool quoted = false;
  for (size_t i = 0; i < n; ++i) {
    const unsigned char c = s[i];
    if (!c || c == '\n') return false;
    if (c >= 128) {
      const unsigned count = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
      if (!quoted || c < 0xC2 || c > 0xF4 || i + count >= n) return false;
      uint32_t cp = c & (0x7F >> (count + 1));
      for (unsigned j = 0; j < count; ++j) {
        const unsigned char next = s[++i];
        if ((next & 0xC0) != 0x80) return false;
        cp = (cp << 6) | (next & 0x3F);
      }
      if ((count == 2 && cp < 0x800) || (count == 3 && cp < 0x10000) ||
          cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    } else if (quoted) {
      if (c < 32) return false;
      if (c == '"') quoted = false;
      else if (c == '\\' && !escapeValid(s, n, i)) return false;
    } else if (c == '"') quoted = true;
    else if (c == '{' || c == '[') {
      if (++depth > 12) return false;
    } else if (c == '}' || c == ']') {
      if (!depth) return false;
      --depth;
    } else if (c == ':' || c == ',') {
      if (++separators > 128) return false;
    } else if (digit(c) || c == '-') {
      size_t j = i + (c == '-');
      if (j == n || !digit(s[j])) return false;
      if (s[j++] == '0' && j < n && digit(s[j])) return false;
      while (j < n && digit(s[j])) ++j;
      if (j < n && s[j] == '.') {
        if (++j == n || !digit(s[j])) return false;
        while (j < n && digit(s[j])) ++j;
      }
      if (j < n && (s[j] == 'e' || s[j] == 'E')) {
        ++j;
        if (j < n && (s[j] == '+' || s[j] == '-')) ++j;
        if (j == n || !digit(s[j])) return false;
        while (j < n && digit(s[j])) ++j;
      }
      i = j - 1;
    } else if (c < 32 && c != '\t' && c != '\r') return false;
  }
  return !quoted && !depth;
}

bool uniqueKeys(const cJSON* node) {
  for (const cJSON* item = node->child; item; item = item->next) {
    if (item->string) {
      for (const cJSON* other = item->next; other; other = other->next)
        if (!std::strcmp(item->string, other->string)) return false;
    }
    if (!uniqueKeys(item)) return false;
  }
  return true;
}
size_t failure(Reply& out, const char* id, int code, const char* message) {
  return std::snprintf(out, sizeof(out),
    R"({"jsonrpc":"2.0","id":%s,"error":{"code":%d,"message":"%s"}})", id, code, message);
}
size_t success(Reply& out, const char* id, const char* data) {
  return std::snprintf(out, sizeof(out), R"({"jsonrpc":"2.0","id":%s,"result":%s})",id,data);
}
size_t toolResult(Reply& out, const char* id, bool status, const char* text, bool repeat = false) {
  // Control replies are short ASCII codes generated by AcControl::formatReply.
  if (!text || !*text || strnlen(text, 21) > 20) text = "IR ERROR";
  for (const char* p = text; *p; ++p)
    if (*p < 32 || *p > 126 || *p == '"' || *p == '\\') { text = "IR ERROR"; break; }
  const bool repeatOk = !std::strncmp(text,"REPEATING ",10) || !std::strcmp(text,"REPEAT STOPPED") ||
                        !std::strncmp(text,"ON ACK ",7) || !std::strncmp(text,"OFF ACK ",8);
  const bool ok = repeat ? repeatOk : status ? !std::strncmp(text, "STATUS ", 7) : !std::strncmp(text, "IR SENT", 7);
  return std::snprintf(out, sizeof(out),
    R"({"jsonrpc":"2.0","id":%s,"result":{"content":[{"type":"text","text":"%s"}],"isError":%s}})",
    id,text,ok?"false":"true");
}
}  // namespace

void AcMcpSession::reset() {
  phase_ = Phase::New;
  numberCount_ = stringCount_ = 0;
  pendingId_[0] = 0;
}
AcMcpSession::IdCheck AcMcpSession::rememberNumber(int64_t id) {
  size_t i = 0;
  while (i < numberCount_ && numbers_[i].last < id) ++i;
  if (i < numberCount_ && numbers_[i].first <= id) return IdCheck::Duplicate;
  const bool left = i && numbers_[i-1].last == id-1;
  const bool right = i < numberCount_ && numbers_[i].first == id+1;
  if (left && right) {
    numbers_[i-1].last = numbers_[i].last;
    std::memmove(numbers_+i,numbers_+i+1,(--numberCount_-i)*sizeof(Range));
  } else if (left) numbers_[i-1].last = id;
  else if (right) numbers_[i].first = id;
  else {
    if (numberCount_ == sizeof(numbers_)/sizeof(*numbers_)) return IdCheck::Full;
    std::memmove(numbers_+i+1,numbers_+i,(numberCount_-i)*sizeof(Range));
    numbers_[i] = {id,id};
    ++numberCount_;
  }
  return IdCheck::Fresh;
}
AcMcpSession::IdCheck AcMcpSession::rememberString(const char* id) {
  uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(id); *p; ++p)
    hash = (hash ^ *p) * 1099511628211ULL;
  for (size_t i = 0; i < stringCount_; ++i) if (strings_[i] == hash) return IdCheck::Duplicate;
  if (stringCount_ == sizeof(strings_)/sizeof(*strings_)) return IdCheck::Full;
  strings_[stringCount_++] = hash;
  return IdCheck::Fresh;
}

size_t AcMcpSession::request(const char* line, size_t length, Handler handle, Reply& reply) {
  reply[0] = 0;
  if (!frameValid(line,length)) return failure(reply,"null",-32700,"Parse error");
  const char* end = nullptr;
  Document doc(cJSON_ParseWithLengthOpts(line,length,&end,false),cJSON_Delete);
  if (!doc) return failure(reply,"null",-32700,"Parse error");
  while (end < line+length && (*end == ' ' || *end == '\t' || *end == '\r')) ++end;
  if (end != line+length) return failure(reply,"null",-32700,"Parse error");
  const auto* method = field(doc.get(),"method");
  const auto* id = field(doc.get(),"id");
  const auto* params = field(doc.get(),"params");
  if (!cJSON_IsObject(doc.get()) || !uniqueKeys(doc.get()) || !equals(field(doc.get(),"jsonrpc"),"2.0") ||
      !cJSON_IsString(method) || field(doc.get(),"result") || field(doc.get(),"error"))
    return failure(reply,"null",-32600,"Invalid request");
  if (!id) {
    if (equals(method,"notifications/initialized") && phase_ == Phase::Initializing &&
        (!params || cJSON_IsObject(params))) phase_ = Phase::Ready;
    return 0;  // notifications have no response and cannot dispatch a control command
  }
  char encodedId[sizeof(pendingId_)]{};
  IdCheck check;
  if (cJSON_IsNumber(id) && std::isfinite(id->valuedouble) &&
      std::fabs(id->valuedouble) <= 9007199254740991.0 && std::trunc(id->valuedouble) == id->valuedouble) {
    const auto num = static_cast<int64_t>(id->valuedouble);
    std::snprintf(encodedId,sizeof(encodedId),"%lld",static_cast<long long>(num));
    check = rememberNumber(num);
  } else if (cJSON_IsString(id) && cJSON_PrintPreallocated(const_cast<cJSON*>(id),encodedId,sizeof(encodedId),false)) {
    check = rememberString(id->valuestring);
  } else return failure(reply,"null",-32600,"Invalid request id");
  if (check == IdCheck::Duplicate) return failure(reply,encodedId,-32600,"Duplicate request id");
  if (check == IdCheck::Full) return failure(reply,encodedId,-32001,"Request id history full; reconnect");
  if (params && !cJSON_IsObject(params)) return failure(reply,encodedId,-32602,"Invalid params");
  if (equals(method,"ping")) return success(reply,encodedId,"{}");
  if (equals(method,"initialize")) {
    const auto* version = field(params,"protocolVersion");
    const auto* info = field(params,"clientInfo");
    if (phase_ != Phase::New) return failure(reply,encodedId,-32600,"Already initialized");
    if (!cJSON_IsString(version) || !cJSON_IsObject(field(params,"capabilities")) ||
        !cJSON_IsString(field(info,"name")) || !cJSON_IsString(field(info,"version")))
      return failure(reply,encodedId,-32602,"Invalid initialize params");
    phase_ = Phase::Initializing;
    const char* selected = equals(version,"2025-06-18") ? "2025-06-18" : "2025-11-25";
    char data[192];
    std::snprintf(data,sizeof(data),
      R"({"protocolVersion":"%s","capabilities":{"tools":{}},"serverInfo":{"name":"polyglot-ac","version":"1.0"}})",selected);
    return success(reply,encodedId,data);
  }
  if (phase_ != Phase::Ready) return failure(reply,encodedId,-32002,"Initialize session first");
  if (equals(method,"tools/list")) {
    if (field(params,"cursor")) return failure(reply,encodedId,-32602,"Unknown cursor");
    if (!isNodeB_) return success(reply,encodedId,tools);
    // Append B's tools before the closing array and object in the base inventory.
    static_assert(sizeof(tools) + sizeof(repeatTools) + sizeof(pendingId_) + 48 < sizeof(Reply));
    return std::snprintf(reply,sizeof(reply),R"({"jsonrpc":"2.0","id":%s,"result":%.*s%s]}})",
                         encodedId, static_cast<int>(sizeof(tools)-3), tools, repeatTools);
  }
  if (!equals(method,"tools/call")) return failure(reply,encodedId,-32601,"Method not found");
  if (!params) return failure(reply,encodedId,-32602,"Expected tool name");
  for (const cJSON* param = params->child; param; param = param->next) {
    if (std::strcmp(param->string,"name") && std::strcmp(param->string,"arguments") &&
        !(std::strcmp(param->string,"_meta") == 0 && cJSON_IsObject(param)))
      return failure(reply,encodedId,-32602,"Invalid tool parameter");
  }
  const auto* name = field(params,"name");
  const auto* args = field(params,"arguments");
  const bool configure = isNodeB_ && equals(name,"ac_configure_repeat");
  char wire[AcRepeatSettings::wireCapacity];
  if (configure) {
    AcRepeatSettings settings;
    uint32_t temperature;
    if (!cJSON_IsObject(args) || cJSON_GetArraySize(args) != 3 ||
        !readInterval(field(args,"temperature_c"), temperature) ||
        !readInterval(field(args,"ir_interval_ms"), settings.irIntervalMs) ||
        !readInterval(field(args,"radio_interval_ms"), settings.radioIntervalMs))
      return failure(reply,encodedId,-32602,"Expected temperature_c, ir_interval_ms and radio_interval_ms");
    settings.temperature = static_cast<int>(temperature);
    if (!settings.valid()) return failure(reply,encodedId,-32602,"Temperature must be 17 to 30 C");
    settings.format(wire);
  } else if (args && (!cJSON_IsObject(args) || args->child))
    return failure(reply,encodedId,-32602,"Expected empty arguments");
  const bool status = equals(name,"ac_status");
  const char* control = status ? "STATUS" : equals(name,"ac_turn_on") ? "ON" : equals(name,"ac_turn_off") ? "OFF" : nullptr;
  if (!control && isNodeB_) {
    if (configure) control = wire;
    else if (equals(name, "ac_repeat_cool_24")) control = "REPEAT 24";
    else if (equals(name, "ac_repeat_off")) control = "REPEAT AC OFF";
    else if (equals(name, "ac_stop_repeat")) control = "REPEAT OFF";
    else if (equals(name, "ac_repeat_status")) control = "REPEAT?";
  }
  if (!control) return failure(reply,encodedId,-32602,"Unknown tool");
  if (!handle || pending()) return toolResult(reply,encodedId,status,"BUSY");
  char board[21]{};
  handle(control,board,sizeof(board));
  board[sizeof(board)-1] = 0;
  if (std::strcmp(board,"WAITING")) return toolResult(reply,encodedId,status,board,configure || !std::strncmp(control,"REPEAT",6));
  std::strcpy(pendingId_,encodedId);
  pendingStatus_ = status;
  return 0;
}

size_t AcMcpSession::complete(const char* boardResult, Reply& reply) {
  reply[0] = 0;
  if (!pending()) return 0;
  const size_t n = toolResult(reply,pendingId_,pendingStatus_,boardResult);
  pendingId_[0] = 0;
  return n;
}
}  // namespace finale
#endif
