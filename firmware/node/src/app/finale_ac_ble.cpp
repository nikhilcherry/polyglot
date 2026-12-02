#if defined(ARDUINO) && defined(POLYGLOT_AC_REMOTE)
#include "app/finale_ac_ble.h"
#include "app/finale_ac_repeat_settings.h"
#include "app/finale_ac_ble_stream.h"
#include "app/finale_ac_mcp.h"

#include <Arduino.h>
#include <cstring>
#include <esp32-hal-bt.h>
#include <esp_bt_main.h>
#include <esp_gap_ble_api.h>
#include <esp_gatts_api.h>

namespace finale {
namespace {

#ifdef POLYGLOT_AC_ACCESS_CODE
constexpr char accessCode[] = POLYGLOT_AC_ACCESS_CODE;
#else
constexpr char accessCode[] = "";  // A build missing its local PIN leaves BLE off.
#endif
constexpr size_t maxCommand = 11;  // AUTH plus a space and six digits
constexpr size_t maxReply = 20;
constexpr uint16_t noClient = UINT16_MAX;
constexpr uint32_t maxQueueAge = 2000, pinHoldoff = 60000;

// 8ce21000-2a89-448d-975c-8875a04fa451, in BLE little-endian order.
uint8_t serviceId[] = {0x51,0xa4,0x4f,0xa0,0x75,0x88,0x5c,0x97,0x8d,0x44,0x89,0x2a,0x00,0x10,0xe2,0x8c};
uint8_t writeId[16], replyId[16], mcpWriteId[16], mcpReplyId[16];
uint16_t serviceType = ESP_GATT_UUID_PRI_SERVICE;
uint16_t characteristicType = ESP_GATT_UUID_CHAR_DECLARE;
uint16_t subscriptionType = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
uint8_t writeProperties = ESP_GATT_CHAR_PROP_BIT_WRITE;
uint8_t replyProperties = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY;
uint8_t indicateProperties = ESP_GATT_CHAR_PROP_BIT_INDICATE;
uint8_t empty[] = {0,0};

enum Attribute { Service, WriteDeclaration, WriteValue, ReplyDeclaration, ReplyValue, Subscription,
                 McpWriteDeclaration, McpWriteValue, McpReplyDeclaration, McpReplyValue, McpSubscription, Count };
esp_gatts_attr_db_t attributes[Count] = {
  {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&serviceType), ESP_GATT_PERM_READ, 16, 16, serviceId}},
  {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&characteristicType), ESP_GATT_PERM_READ, 1, 1, &writeProperties}},
  {{ESP_GATT_RSP_BY_APP}, {16, writeId, ESP_GATT_PERM_WRITE, maxCommand, 0, empty}},
  {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&characteristicType), ESP_GATT_PERM_READ, 1, 1, &replyProperties}},
  {{ESP_GATT_RSP_BY_APP}, {16, replyId, ESP_GATT_PERM_READ, maxReply, 0, empty}},
  {{ESP_GATT_RSP_BY_APP}, {2, reinterpret_cast<uint8_t*>(&subscriptionType), ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE, 2, 2, empty}},
  {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&characteristicType), ESP_GATT_PERM_READ, 1, 1, &writeProperties}},
  {{ESP_GATT_RSP_BY_APP}, {16, mcpWriteId, ESP_GATT_PERM_WRITE, 20, 0, empty}},
  {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&characteristicType), ESP_GATT_PERM_READ, 1, 1, &indicateProperties}},
  {{ESP_GATT_RSP_BY_APP}, {16, mcpReplyId, 0, 20, 0, empty}},
  {{ESP_GATT_RSP_BY_APP}, {2, reinterpret_cast<uint8_t*>(&subscriptionType), ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE, 2, 2, empty}}
};
uint16_t handles[Count]{};
esp_gatt_if_t interfaceId = ESP_GATT_IF_NONE;
char deviceName[] = "Polyglot AC A";
esp_ble_adv_params_t advertising{};
uint8_t advertisingData[21] = {2, ESP_BLE_AD_TYPE_FLAG, 6, 17, ESP_BLE_AD_TYPE_128SRV_CMPL};
uint8_t scanData[sizeof(deviceName)+1] = {sizeof(deviceName), ESP_BLE_AD_TYPE_NAME_CMPL};
bool advertisingConfigured = false, nameConfigured = false, serviceStarted = false;

struct Command {
  char text[maxCommand+1]{};
  uint32_t session = 0, queuedAt = 0;
};
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
uint16_t client = noClient;
uint32_t session = 0;
bool unlocked = false, subscribed = false;
using Stream = AcBleStream<AcMcpSession::MAX_REQUEST,AcMcpSession::MAX_REPLY>;
Stream stream;
AcMcpSession rpc;  // used only by the main loop
bool mcpSubscribed = false, congested = false;
uint32_t rpcGeneration = 0, handlerSession = 0, dispatchGeneration = 0;
bool indicationOutstanding = false, restartAdvertising = false;
uint32_t indicationGeneration = 0;
char rpcRequest[AcMcpSession::MAX_REQUEST+1], rpcReply[AcMcpSession::MAX_REPLY+1];
Command pending;
char lastReply[maxReply+1] = "LOCKED";
unsigned failedPins = 0;
uint32_t lastFailure = 0;
// Only the main loop owns the outstanding radio/IR operation. Its final reply
// belongs to the phone session that admitted it, even if a new phone connects.
enum class ResultOwner { None, Plain, Mcp };
ResultOwner resultOwner = ResultOwner::None;
uint32_t resultSession = 0;
uint32_t resultConnection = 0;

void advertiseWhenReady() {
  if (serviceStarted && advertisingConfigured && nameConfigured) esp_ble_gap_start_advertising(&advertising);
}

void gapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* p) {
  if (event == ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT) {
    advertisingConfigured = p->adv_data_raw_cmpl.status == ESP_BT_STATUS_SUCCESS;
    advertiseWhenReady();
  } else if (event == ESP_GAP_BLE_SCAN_RSP_DATA_RAW_SET_COMPLETE_EVT) {
    nameConfigured = p->scan_rsp_data_raw_cmpl.status == ESP_BT_STATUS_SUCCESS;
    advertiseWhenReady();
  }
}

void newSession(uint16_t connection) {
  portENTER_CRITICAL(&mux);
  client = connection;
  ++session;
  unlocked = false;
  subscribed = false;
  mcpSubscribed = congested = false;
  indicationOutstanding = false;
  restartAdvertising = connection == noClient;
  ++rpcGeneration;
  stream.reset();
  pending = {};
  strcpy(lastReply, "LOCKED");
  portEXIT_CRITICAL(&mux);
}

void reply(uint32_t generation, const char* text) {
  if (!text || !text[0] || strnlen(text, maxReply+1) > maxReply) text = "ERR reply";
  portENTER_CRITICAL(&mux);
  const bool valid = client != noClient && session == generation;
  const uint16_t destination = client;
  const bool notify = valid && subscribed;
  if (valid) strcpy(lastReply, text);
  portEXIT_CRITICAL(&mux);
  if (notify) esp_ble_gatts_send_indicate(interfaceId, destination, handles[ReplyValue], strlen(text),
      reinterpret_cast<uint8_t*>(const_cast<char*>(text)), false);
}

void handleWrite(esp_ble_gatts_cb_param_t* p) {
  const auto& w = p->write;
  const bool command = w.handle == handles[WriteValue];
  const bool mcpCommand = w.handle == handles[McpWriteValue];
  if (!command && !mcpCommand && w.handle != handles[Subscription] && w.handle != handles[McpSubscription]) return;
  esp_gatt_status_t status = ESP_GATT_OK;
  const uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  if (w.conn_id != client || !w.need_rsp || w.is_prep || w.offset) status = ESP_GATT_REQ_NOT_SUPPORTED;
  else if (command) {
    if (!w.len || w.len > maxCommand || memchr(w.value, 0, w.len)) status = ESP_GATT_INVALID_ATTR_LEN;
    else if (pending.text[0]) status = ESP_GATT_BUSY;
    else {
      memcpy(pending.text, w.value, w.len);
      pending.text[w.len] = 0;
      pending.session = session;
      pending.queuedAt = now;
    }
  } else if (mcpCommand) {
    if (!unlocked) status = ESP_GATT_INSUF_AUTHORIZATION;
    else if (!mcpSubscribed) status = ESP_GATT_REQ_NOT_SUPPORTED;
    else if (!w.len || w.len > Stream::chunkSize) status = ESP_GATT_INVALID_ATTR_LEN;
    else if (!stream.append(w.value, w.len)) status = ESP_GATT_BUSY;
  } else if (w.handle == handles[McpSubscription]) {
    if (w.len != 2 || w.value[1] || (w.value[0] != 0 && w.value[0] != 2)) status = ESP_GATT_INVALID_PDU;
    else if (w.value[0] == 0 && mcpSubscribed) {
      mcpSubscribed = false;
      ++rpcGeneration;
      stream.reset();
    } else if (w.value[0] == 2) mcpSubscribed = true;
  } else if (w.len == 2 && w.value[1] == 0 && w.value[0] <= 1) {
    subscribed = w.value[0] == 1;
  } else status = ESP_GATT_INVALID_PDU;
  portEXIT_CRITICAL(&mux);
  if (w.need_rsp) esp_ble_gatts_send_response(interfaceId,w.conn_id,w.trans_id,status,nullptr);
}

void handleRead(esp_ble_gatts_cb_param_t* p) {
  const auto& r = p->read;
  if (r.handle != handles[ReplyValue] && r.handle != handles[Subscription] && r.handle != handles[McpSubscription]) return;
  esp_gatt_rsp_t response{};
  auto& value = response.attr_value;
  value.handle = r.handle;
  value.offset = r.offset;
  portENTER_CRITICAL(&mux);
  const bool allowed = r.conn_id == client;
  if (r.handle == handles[ReplyValue]) {
    value.len = strlen(lastReply);
    memcpy(value.value,lastReply,value.len);
  } else {
    value.len = 2;
    value.value[0] = r.handle == handles[McpSubscription] ? (mcpSubscribed ? 2 : 0) : subscribed;
  }
  portEXIT_CRITICAL(&mux);
  const auto status = !allowed ? ESP_GATT_INSUF_AUTHORIZATION :
                      r.offset > value.len ? ESP_GATT_INVALID_OFFSET : ESP_GATT_OK;
  if (status == ESP_GATT_OK && r.offset) {
    value.len -= r.offset;
    memmove(value.value,value.value+r.offset,value.len);
  }
  esp_ble_gatts_send_response(interfaceId,r.conn_id,r.trans_id,status,status == ESP_GATT_OK ? &response : nullptr);
}

void gattEvent(esp_gatts_cb_event_t event, esp_gatt_if_t iface, esp_ble_gatts_cb_param_t* p) {
  switch (event) {
    case ESP_GATTS_REG_EVT:
      if (p->reg.status != ESP_GATT_OK) return;
      interfaceId = iface;
      esp_ble_gap_set_device_name(deviceName);
      esp_ble_gap_config_adv_data_raw(advertisingData,sizeof(advertisingData));
      esp_ble_gap_config_scan_rsp_data_raw(scanData,sizeof(scanData));
      esp_ble_gatts_create_attr_tab(attributes,iface,Count,0);
      break;
    case ESP_GATTS_CREAT_ATTR_TAB_EVT:
      if (p->add_attr_tab.status == ESP_GATT_OK && p->add_attr_tab.num_handle == Count) {
        memcpy(handles,p->add_attr_tab.handles,sizeof(handles));
        esp_ble_gatts_start_service(handles[Service]);
      }
      break;
    case ESP_GATTS_START_EVT:
      serviceStarted = p->start.status == ESP_GATT_OK;
      advertiseWhenReady();
      break;
    case ESP_GATTS_CONNECT_EVT:
      if (client == noClient) newSession(p->connect.conn_id);
      else esp_ble_gatts_close(iface, p->connect.conn_id);
      break;
    case ESP_GATTS_DISCONNECT_EVT:
      if (p->disconnect.conn_id == client) newSession(noClient);
      break;
    case ESP_GATTS_CONGEST_EVT:
      portENTER_CRITICAL(&mux);
      if (p->congest.conn_id == client) congested = p->congest.congested;
      portEXIT_CRITICAL(&mux);
      break;
    case ESP_GATTS_CONF_EVT: {
      bool close = false;
      portENTER_CRITICAL(&mux);
      if (p->conf.conn_id == client && p->conf.handle == handles[McpReplyValue] && indicationOutstanding) {
        indicationOutstanding = false;
        if (p->conf.status != ESP_GATT_OK) {
          // The peer may have received a prefix. A fresh connection starts cleanly.
          close = true;
          unlocked = mcpSubscribed = false;
          ++rpcGeneration;
          stream.reset();
        } else if (indicationGeneration == rpcGeneration) stream.confirmed();
      }
      portEXIT_CRITICAL(&mux);
      if (close) esp_ble_gatts_close(iface, p->conf.conn_id);
      break;
    }
    case ESP_GATTS_WRITE_EVT: handleWrite(p); break;
    case ESP_GATTS_READ_EVT: handleRead(p); break;
    default: break;
  }
}

bool allowedCommand(const char* command) {
  if (!strncmp(command, "COOL ", 5)) {
    AcRepeatSettings settings;
    return AcRepeatSettings::parse(command, settings);
  }
#ifdef POLYGLOT_A_IR_PIN
  if (!strcmp(command,"IR24 ON") || !strcmp(command,"IR24 OFF") || !strcmp(command,"IR24?")) return true;
#endif
  if (!strcmp(command,"REPEAT?") || !strcmp(command,"REPEAT 24") ||
      !strcmp(command,"REPEAT AC OFF") || !strcmp(command,"REPEAT OFF")) return true;
  if (!strcmp(command,"ON") || !strcmp(command,"OFF") || !strcmp(command,"UP") ||
      !strcmp(command,"DOWN") || !strcmp(command,"STATUS")) return true;
  if (strlen(command) != 6 || strncmp(command,"SET ",4)) return false;
  return command[4] >= '1' && command[4] <= '3' && command[5] >= '0' && command[5] <= '9' &&
         strcmp(command+4,"17") >= 0 && strcmp(command+4,"30") <= 0;
}

// Send at most one 20-byte indication per confirmation. An application-level
// retry of an admitted tool call is never needed to move a response forward.
void flushIndication() {
  static uint32_t lastRefusal = 0;
  const uint32_t now = millis();
  if (now - lastRefusal < 20) return;
  uint8_t chunk[Stream::chunkSize];
  size_t count = 0;
  portENTER_CRITICAL(&mux);
  const uint16_t destination = client;
  const uint32_t generation = rpcGeneration;
  if (unlocked && mcpSubscribed && !congested && !indicationOutstanding) {
    count = stream.next(chunk);
    if (count) {
      indicationOutstanding = true;
      indicationGeneration = generation;
    }
  }
  portEXIT_CRITICAL(&mux);
  if (count && esp_ble_gatts_send_indicate(interfaceId, destination, handles[McpReplyValue],
                                           count, chunk, true) != ESP_OK) {
    lastRefusal = now;
    portENTER_CRITICAL(&mux);
    if (indicationOutstanding && indicationGeneration == generation) {
      indicationOutstanding = false;
      if (rpcGeneration == generation) stream.refused();
    }
    portEXIT_CRITICAL(&mux);
  }
}

void queueRpcReply(uint32_t generation, size_t count) {
  if (!count) return;
  portENTER_CRITICAL(&mux);
  // take() reserves a free response slot. While a tool is pending no further
  // request is dispatched, so its completion has the same reservation.
  if (unlocked && mcpSubscribed && generation == rpcGeneration) stream.reply(rpcReply, count);
  portEXIT_CRITICAL(&mux);
}

AcBleHandler boardHandler = nullptr;
void dispatchRpcCommand(const char* command, char* response, size_t capacity) {
  portENTER_CRITICAL(&mux);
  const bool admitted = unlocked && mcpSubscribed && rpcGeneration == dispatchGeneration;
  portEXIT_CRITICAL(&mux);
  if (admitted && boardHandler && allowedCommand(command)) boardHandler(command, response, capacity);
  else snprintf(response, capacity, "NOT READY");
}

void pollRpc(AcBleHandler handle) {
  flushIndication();
  portENTER_CRITICAL(&mux);
  const uint32_t generation = rpcGeneration;
  const uint32_t connection = session;
  portEXIT_CRITICAL(&mux);
  // CCCD toggles discard stream fragments, but the same connection keeps its
  // initialized MCP session and used request IDs.
  if (connection != handlerSession) {
    rpc.reset();
    handlerSession = connection;
  }
  if (rpc.pending()) return;
  size_t length = 0;
  portENTER_CRITICAL(&mux);
  const bool taken = unlocked && mcpSubscribed && rpcGeneration == generation && stream.take(rpcRequest, length);
  portEXIT_CRITICAL(&mux);
  if (!taken) return;
  boardHandler = handle;
  dispatchGeneration = generation;
  const size_t count = rpc.request(rpcRequest, length, dispatchRpcCommand, rpcReply);
  if (rpc.pending()) {
    resultOwner = ResultOwner::Mcp;
    resultSession = generation;
    resultConnection = connection;
  }
  queueRpcReply(generation, count);
}
} // namespace

bool beginAcBle(char role) {
  if ((role != 'A' && role != 'B') || strlen(accessCode) != 6 || strspn(accessCode,"0123456789") != 6) return false;
  rpc.setBoardRole(role);
  deviceName[sizeof(deviceName)-2] = role;
  memcpy(writeId,serviceId,16); writeId[12] = 1;
  memcpy(replyId,serviceId,16); replyId[12] = 2;
  memcpy(mcpWriteId,serviceId,16); mcpWriteId[12] = 3;
  memcpy(mcpReplyId,serviceId,16); mcpReplyId[12] = 4;
  memcpy(advertisingData+5,serviceId,16);
  memcpy(scanData+2,deviceName,strlen(deviceName));
  advertising.adv_int_min = 0x80;
  advertising.adv_int_max = 0xc0;
  advertising.adv_type = ADV_TYPE_IND;
  advertising.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
  advertising.channel_map = ADV_CHNL_ALL;
  advertising.adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY;
  return btStart() && esp_bluedroid_init() == ESP_OK && esp_bluedroid_enable() == ESP_OK &&
         esp_ble_gap_register_callback(gapEvent) == ESP_OK && esp_ble_gatts_register_callback(gattEvent) == ESP_OK &&
         esp_ble_gatts_app_register(0) == ESP_OK;
}

void pollAcBle(AcBleHandler handle) {
  Command cmd;
  portENTER_CRITICAL(&mux);
  const bool advertise = restartAdvertising;
  restartAdvertising = false;
  cmd = pending;
  pending = {};
  const bool authorized = unlocked && client != noClient && session == cmd.session;
  portEXIT_CRITICAL(&mux);
  // Start the next connection after the main loop has finished sending to the
  // earlier one. A reused Bluedroid connection ID cannot receive an old reply.
  if (advertise) advertiseWhenReady();
  pollRpc(handle);
  if (!cmd.text[0]) return;
  const uint32_t now = millis();
  if (now-cmd.queuedAt > maxQueueAge) return reply(cmd.session,"TIMEOUT");
  if (!strncmp(cmd.text,"AUTH ",5)) {
    if (failedPins >= 3 && now-lastFailure < pinHoldoff) return reply(cmd.session,"ERR try later");
    if (failedPins >= 3) failedPins = 0;
    if (strcmp(cmd.text+5,accessCode)) {
      ++failedPins;
      lastFailure = now;
      return reply(cmd.session,"ERR PIN");
    }
    failedPins = 0;
    portENTER_CRITICAL(&mux);
    if (session == cmd.session && client != noClient) unlocked = true;
    portEXIT_CRITICAL(&mux);
    return reply(cmd.session,"OK unlocked");
  }
  if (!authorized) return reply(cmd.session,"LOCKED");
  if (!handle || !allowedCommand(cmd.text)) return reply(cmd.session,"ERR command");
  char result[maxReply+1]{};
  handle(cmd.text,result,sizeof(result));
  result[maxReply] = 0;
  if (!strcmp(result,"WAITING")) {
    resultOwner = ResultOwner::Plain;
    resultSession = cmd.session;
  }
  reply(cmd.session,result);
}

void publishAcBle(const char* text) {
  const auto owner = resultOwner;
  resultOwner = ResultOwner::None;
  if (owner == ResultOwner::Plain) reply(resultSession,text);
  if (owner == ResultOwner::Mcp) {
    if (handlerSession == resultConnection) queueRpcReply(resultSession, rpc.complete(text, rpcReply));
  }
}
} // namespace finale
#endif
