#include "polyglot/wiz_esp.h"
#include "polyglot/wiz_settings.h"
#include "polyglot/wiz_connection.h"
#include <WiFi.h>
#include <cstring>
#include <lwip/inet.h>
#include <lwip/sockets.h>

namespace polyglot {
namespace {
struct PeerSetting { const char* mac; const char* ip; };
constexpr PeerSetting settings[] = { POLYGLOT_WIZ_PEERS {nullptr, nullptr} };
constexpr size_t peerCount = sizeof(settings) / sizeof(settings[0]) - 1;
static_assert(peerCount <= 3, "At most three WiZ peers");
constexpr bool ap = POLYGLOT_WIZ_AP;
constexpr uint32_t apAddress = 0xc0a80401u, apMask = 0xffffff00u;

// Wi-Fi callback runs on a different task. Each transition starts a new
// generation, including loss and recovery between two Automation ticks.
WizConnection connection;
unsigned apStations = 0;  // only accessed on the Wi-Fi event task
bool selectedStation = false;
void network(uint32_t ip, uint32_t subnet) {
  connection.update(ip, subnet, millis());
}
void onWifi(arduino_event_id_t event, arduino_event_info_t info) {
  if (!ap) {
    if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
      const auto& sta = info.wifi_sta_connected;
      selectedStation = sta.ssid_len == std::strlen(POLYGLOT_WIZ_SSID) &&
                        std::memcmp(sta.ssid, POLYGLOT_WIZ_SSID, sta.ssid_len) == 0;
      network(0, 0);
    }
    if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP && selectedStation)
      network(ntohl(info.got_ip.ip_info.ip.addr), ntohl(info.got_ip.ip_info.netmask.addr));
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED || event == ARDUINO_EVENT_WIFI_STA_STOP) {
      selectedStation = false;
      network(0, 0);
    } else if (event == ARDUINO_EVENT_WIFI_STA_LOST_IP) {
      network(0, 0);
    }
    return;
  }
  if (event == ARDUINO_EVENT_WIFI_AP_STOP || event == ARDUINO_EVENT_WIFI_AP_START) {
    apStations = 0;
    network(0, 0);
  } else if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
    ++apStations;
    network(apAddress, apMask);
  } else if (event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) {
    if (apStations) --apStations;
    network(apStations ? apAddress : 0, apStations ? apMask : 0);
  }
}

bool privateIp(uint32_t ip) {
  return ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8;
}
} // namespace

void WizLights::begin() {
  if (begun_) return;
  begun_ = true;
  const size_t ssidLength = std::strlen(POLYGLOT_WIZ_SSID);
  if (!peerCount || !wizInstallationEpoch() || !ssidLength || ssidLength > 32) return;
  for (size_t i = 0; i < peerCount; ++i) {
    in_addr address{};
    if (!settings[i].ip || !settings[i].mac || inet_pton(AF_INET, settings[i].ip, &address) != 1 ||
        !wizParseMac(settings[i].mac, std::strlen(settings[i].mac), peers_[i].mac)) return;
    peers_[i].ip = ntohl(address.s_addr);
    peers_[i].port = 38899;
    if (!privateIp(peers_[i].ip)) return;
  }
  if (!wizPeersValid(peers_, peerCount)) return;
  WiFi.persistent(false);
  WiFi.onEvent(onWifi);
  if (ap) {
    size_t n = std::strlen(POLYGLOT_WIZ_PASSWORD);
    if (n < 8 || n > 63 || !WiFi.mode(WIFI_AP)) return;
    IPAddress addr(192,168,4,1);
    if (!WiFi.softAPConfig(addr, addr, IPAddress(255,255,255,0)) ||
        !WiFi.softAP(POLYGLOT_WIZ_SSID, POLYGLOT_WIZ_PASSWORD)) return;
  } else {
    if (!WiFi.mode(WIFI_STA)) return;
    WiFi.begin(POLYGLOT_WIZ_SSID, POLYGLOT_WIZ_PASSWORD);
  }
  count_ = peerCount;
}

bool WizLights::bulbsReady() const {
  WizConnection::Snapshot snapshot{};
  if (!count_ || !connection.read(millis, transaction_.active(), startGeneration_, snapshot))
    return false;
  const uint32_t ip = snapshot.ip, subnet = snapshot.subnet;
  for (size_t i = 0; i < count_; ++i) {
    const auto target = peers_[i].ip;
    if (ip == target || ((ip ^ target) & subnet) || !(target & ~subnet) ||
        (target & ~subnet) == ~subnet) return false;
  }
  return true;
}

bool WizLights::startBulbs(uint64_t id, bool on, uint32_t now) {
  WizConnection::Snapshot snapshot{};
  if (transaction_.active() || (id >> 32) != wizInstallationEpoch() ||
      !connection.read(millis, false, 0, snapshot) || !bulbsReady()) return false;
  startGeneration_ = snapshot.generation;
  return transaction_.start(id, on, now, snapshot.ip, peers_, count_);
}

BulbPoll WizLights::pollBulbs(uint64_t id, uint32_t now) {
  if (!bulbsReady()) {
    transaction_.stop(id);
    return BulbPoll::Unconfirmed;
  }
  return transaction_.poll(id, now);
}
}
