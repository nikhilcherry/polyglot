// Bluetooth bridge from Shreyas's Wormhole firmware (src/ble/ble_notify.h).
// Only in the *_ble build: the default wired image has no Bluetooth code at all.
//
// The board advertises as "WH-RING" with one service and one notify characteristic:
//   - every LoRa TEXT this board receives is notified (and kept for reads)
//   - once a second: "LINK <rssi> <snr> <up>" for the other board, or "LINK none"
// ring_mute/ring_mute_ble.py listens for these (RING -> mute, OK -> unmute).
#pragma once
#if defined(POLYGLOT_BLE_NOTIFY) && defined(ARDUINO)
#include <Arduino.h>
#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <string>

namespace finale::ble_notify {

constexpr const char* DEVICE_NAME = "WH-RING";
constexpr const char* SERVICE_UUID = "6e400101-b5a3-f393-e0a9-e50e24dcca9e";
constexpr const char* CHAR_UUID = "6e400102-b5a3-f393-e0a9-e50e24dcca9e";

inline BLECharacteristic* characteristic = nullptr;
inline volatile bool connected = false;

class ServerCb : public BLEServerCallbacks {
  void onConnect(BLEServer*) override { connected = true; }
  void onDisconnect(BLEServer* s) override {
    connected = false;
    s->getAdvertising()->start();  // allow the laptop to reconnect
  }
};

// Call after the LoRa radio has started.
inline void begin() {
  if (characteristic) return;
  BLEDevice::init(DEVICE_NAME);
  BLEServer* server = BLEDevice::createServer();
  server->setCallbacks(new ServerCb());
  BLEService* service = server->createService(SERVICE_UUID);
  characteristic = service->createCharacteristic(
      CHAR_UUID, BLECharacteristic::PROPERTY_NOTIFY | BLECharacteristic::PROPERTY_READ);
  characteristic->addDescriptor(new BLE2902());
  service->start();
  BLEAdvertising* adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(SERVICE_UUID);
  adv->start();
}

// One received LoRa text: kept for reads and notified if a laptop is connected.
inline void sendText(const uint8_t* text, size_t length) {
  if (!characteristic) return;
  characteristic->setValue(std::string(reinterpret_cast<const char*>(text), length));
  if (connected) characteristic->notify();
}

// Live status line: notified only, never stored for reads.
inline void sendStatus(const char* text) {
  if (!characteristic || !connected) return;
  const std::string kept = characteristic->getValue();
  characteristic->setValue(std::string(text));
  characteristic->notify();
  characteristic->setValue(kept);
}

}  // namespace finale::ble_notify
#endif
