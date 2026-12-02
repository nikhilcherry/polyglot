// Composition for the two Polyglot images. Node role comes from the enrolled
// board identity; the one-node image runs only on A.
#if defined(POLYGLOT_FINALE) && defined(ARDUINO)
#include <Arduino.h>
#include <atomic>
#include <cstring>
#include <esp_log.h>
#include <esp_random.h>

#include "app/finale_ir_probe.h"
#include "app/finale_ac_control.h"
#include "app/finale_radio.h"
#ifdef POLYGLOT_IR_BRIDGE
#include "app/finale_ir_bridge.h"
#endif
#include "app/finale_usb.h"
#include "display/oled_ui.h"
#include "display/oled_ui_finale.h"
#include "field/arm_gesture.h"
#include "hal/board.h"
#include "hardware/board_config.h"
#include "polyglot/capture_gpio.h"
#include "polyglot/serial_api.h"
#include "polyglot/wiz_esp.h"
#include "polyglot/wiz_settings.h"

namespace {
using namespace polyglot;
using namespace drivelink;

#ifdef POLYGLOT_ONE_NODE
constexpr bool ONE_NODE = true;
#else
constexpr bool ONE_NODE = false;
#endif

class Uart final : public finale::UsbOutput {
 public:
  size_t available() const override { return Serial.availableForWrite(); }
  size_t writeSome(const char* bytes, size_t count) override {
    return Serial.write(reinterpret_cast<const uint8_t*>(bytes), count);
  }
};

#ifdef POLYGLOT_AC_WIRED
// A's USB port is the AC console, so capture events are drained and dropped.
class Discard final : public finale::UsbOutput {
 public:
  size_t available() const override { return 4096; }
  size_t writeSome(const char*, size_t count) override { return count; }
};
#endif

class Node final : public LightServices, public SerialServices, public StoreExecutor, public CaptureObserver {
 public:
  explicit Node(const hal::Identity& id)
      : role_(id.role),
#ifdef POLYGLOT_AC_REMOTE
        ac_(id.nodeId, id.role),
#else
        radio_(id.nodeId, *this),
#endif
        api_(store_, capture_, *this, boot_, false, this) {}

  void begin() {
    nonce(boot_);
#ifdef POLYGLOT_B_IR_PIN
    if (role_ == 'B') ir_probe::begin();
#ifdef POLYGLOT_A_IR_PIN
    if (role_ == 'A') ir_probe::beginNodeA();
#endif
    if (role_ == 'A' || POLYGLOT_B_IR_PIN != board::OLED_RST) oled_ = display::begin();
#else
    oled_ = display::begin();
#endif
    if (!enrolled()) return;
    pinMode(board::PRG_BUTTON, INPUT_PULLUP);
    store_.boot();
    blank_ = std::strcmp(store_.stateName(), "unprovisioned") == 0;
    const bool paired = store_.healthy() && store_.epoch() == wizInstallationEpoch() && store_.epoch();
    storageOk_.store(paired);
    if (role_ == 'A') {
      Serial.setRxBufferSize(2048);
      Serial.setTxBufferSize(4096);
      Serial.begin(115200);
      Serial.setDebugOutput(false);
      if (paired && !store_.reserveIds()) storageOk_.store(false);
      const bool counterReady = source_.begin();
      capture_.begin(captureNowUs(), counterReady, this);
      gate_.begin(captureNowUs() / 1000);
    }
    if (paired) {
      // One worker per board. It owns the store from admission until readback.
      if (xTaskCreate(saveWorker, "pg-store", 8192, this, 1, &worker_) != pdPASS)
        storageOk_.store(false);
    }
#ifdef POLYGLOT_AC_REMOTE
    if (role_ == 'A') ac_.setMonitor(&monitor_);
    ac_.begin();
#else
    if (storageHealthy() && (role_ == 'B' || ONE_NODE)) lights_.begin();
    radio_.begin(millis(), storageHealthy() ? store_.epoch() : 0, store_.highWater());
#endif
  }

  void loopOnce() {
    const uint32_t now = millis();
    if (enrolled()) {
#ifdef POLYGLOT_AC_REMOTE
      ac_.tick();
#ifndef POLYGLOT_AC_WIRED
      if (role_ == 'B' && !ac_.irBusy() && ir_probe::poll()) ir_probe::writeStatus(readiness());
#endif
#else
      if (blank_ && wizInstallationEpoch()) provision(now);
      radio_.tick();
#ifdef POLYGLOT_B_IR_PIN
      if (ir_probe::poll()) ir_probe::writeStatus(readiness());
#endif
#endif
      if (role_ == 'A') pollReceiver();
    }
    if (oled_ && now - rendered_ >= 250) {
      rendered_ = now;
      display::FinaleView view{role_, latest_, readiness()};
#ifdef POLYGLOT_AC_REMOTE
      view.receivedFromB = ac_.receivedFromB();
      view.repeatTemperature = ac_.repeatTemperature();
#ifdef POLYGLOT_A_IR_PIN
      view.emitterArmed = ac_.emitterArmed();
      view.emissions = ac_.emissions();
#endif
#endif
      display::renderFinale(view);
    }
    if (oled_) display::pump();
  }

  bool storageHealthy() const override {
    return storageOk_.load() && (role_ != 'A' || (save_.load() == Idle && store_.healthy()));
  }
#ifdef POLYGLOT_AC_REMOTE
  // The AC build owns the SX1262. USB light actions stay unavailable.
  bool executionAllowed() const override { return false; }
  bool actionBusy() const override { return false; }
  const char* submit(uint8_t, uint64_t&) override { return "unavailable"; }
#else
  bool executionAllowed() const override { return storageHealthy() && radio_.ready(); }
  bool actionBusy() const override { return radio_.busy(); }
  const char* submit(uint8_t action, uint64_t& id) override {
    if (capture_.experimentActive()) return "busy";
    return radio_.submit(action, 0, millis(), id);
  }
#endif
  const AcMonitor* acMonitor() const override { return &monitor_; }
  void nonce(char out[33]) override {
    constexpr char digits[] = "0123456789abcdef";
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    for (unsigned i = 0; i < sizeof(bytes); ++i) {
      out[2*i] = digits[bytes[i] >> 4];
      out[2*i + 1] = digits[bytes[i] & 15];
    }
    out[32] = 0;
  }
  bool nextId(uint64_t& id) override { return role_ == 'A' && store_.nextId(id); }

  const char* start(const StoreMutation& mutation) override {
    if (role_ != 'A' || !worker_ || !storageOk_.load()) return "store_error";
    if (save_.load() != Idle) return "busy";
    mutation_ = mutation;
    startWorker();
    return nullptr;
  }
  bool finished(const char*& error) override {
    auto state = save_.load();
    if (state == Saving || state == Idle) return false;
    error = writeError_;
    save_.store(Idle);
    return true;
  }

  bool startSave(uint64_t id) override {
    if (!worker_ || !storageHealthy() || save_.load() == Saving) return false;
    saveId_ = id;
    startWorker();
    return true;
  }
  SavePoll pollSave(uint64_t id) override {
    if (id != saveId_) return SavePoll::Error;
    switch (save_.load()) {
      case Saving: return SavePoll::Pending;
      case Verified: return SavePoll::Verified;
      default: return SavePoll::Error;
    }
  }
  bool bulbsReady() const override { return lights_.bulbsReady(); }
  bool startBulbs(uint64_t id, bool on, uint32_t now) override { return lights_.startBulbs(id, on, now); }
  BulbPoll pollBulbs(uint64_t id, uint32_t now) override { return lights_.pollBulbs(id, now); }
  void stopBulbs(uint64_t id) override { lights_.stopBulbs(id); }
  void progress(const LightProgress& event) override {
    latest_ = event;
    if (role_ == 'A') usb_.progress(event);
  }

 private:
  enum SaveState { Idle, Saving, Verified, Failed };
  void startWorker() {
    save_.store(Saving);
    xTaskNotifyGive(worker_);
  }
  static void saveWorker(void* arg) {
    Node& node = *static_cast<Node*>(arg);
    for (;;) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      if (node.save_.load() != Saving) continue;
      if (node.role_ == 'B') {
        const bool ok = node.store_.saveHighWater(node.saveId_);
        if (!ok) node.storageOk_.store(false);
        node.save_.store(ok ? Verified : Failed);
      } else {
        node.writeError_ = node.mutation_.perform(node.store_);
        if (!node.store_.healthy()) node.storageOk_.store(false);
        node.save_.store(node.writeError_ ? Failed : Verified);
      }
    }
  }

  bool enrolled() const { return role_ == 'A' || (!ONE_NODE && role_ == 'B'); }
  const char* readiness() const {
    if (!enrolled()) return "Board not enrolled";
#ifdef POLYGLOT_AC_REMOTE
    return ac_.readiness();
#else
    if (blank_) {
      if (!wizInstallationEpoch()) return "Set installation epoch";
      using field::ArmState;
      return gesture_.state() == ArmState::Confirm || gesture_.state() == ArmState::ConfirmWaitRelease
          ? "Pair? release then click" : "Hold PRG 3s to pair";
    }
    if (role_ == 'A' && save_.load() != Idle) return "Saving / checking flash";
    if (!storageHealthy()) return "Storage / pairing needed";
    if (role_ == 'A' && capture_.experimentActive()) return "Experiment / receive only";
    if (!radio_.ready()) return "Link unavailable";
    if ((role_ == 'B' || ONE_NODE) && !bulbsReady()) return "Lights unavailable";
    return "Ready";
#endif
  }
  void provision(uint32_t now) {
    if (gesture_.update(digitalRead(board::PRG_BUTTON) == LOW, now) != field::ArmAction::Arm) return;
    if (role_ == 'A' && (capture_.experimentActive() || api_.uploadActive() || !api_.accepting())) return;
    if (store_.provision(wizInstallationEpoch())) ESP.restart();
    blank_ = false;
  }

  void observeCapture(const Capture& capture) override {
    monitor_.observe(capture);
#ifdef POLYGLOT_IR_BRIDGE
    if (role_ == 'A') finale::ir_bridge::observe(capture);
#endif
    output_.observe(capture, storageHealthy() ? store_.triggers() : TriggerTable{});
  }

  void pollReceiver() {
    const auto wasExperiment = capture_.experimentActive();
    const auto generation = storageHealthy() ? store_.generation() : 0;
    capture_.poll(captureNowUs());
    if (reserving_) {
      const char* error = nullptr;
      if (finished(error)) {
        reserving_ = false;
        if (error) storageOk_.store(false);
        capture_.noteUnavailable();
      }
    }
#ifndef POLYGLOT_AC_WIRED
    for (unsigned n = 0; !reserving_ && n < 64 && api_.accepting() && Serial.available(); ++n) {
      int byte = Serial.read();
      if (byte < 0) break;
      api_.feed(static_cast<char>(byte), captureNowUs());
    }
#endif
    api_.tick(captureNowUs());
    const uint64_t nowMs = captureNowUs() / 1000;
    const bool experiment = capture_.experimentActive();
    const auto afterGeneration = storageHealthy() ? store_.generation() : 0;
    if (experiment != wasExperiment || generation != afterGeneration) gate_.block(nowMs);
    if (lossCount_ != capture_.lossEvents()) {
      lossCount_ = capture_.lossEvents();
      gate_.block(nowMs);
      if (experiment || wasExperiment) usb_.captureLoss();
    }

    usb_.pump(api_, output_, boot_, uart_, nowMs);
    RuleRef rules[32];
    const size_t count = storageHealthy() ? store_.ruleRefs(rules) : 0;
    const uint8_t rule = gate_.poll(nowMs, capture_.receiverIdle(), afterGeneration, rules, count);
    if (rule && !experiment && executionAllowed()) {
#ifndef POLYGLOT_AC_REMOTE
      uint64_t id;
      radio_.submit(store_.ruleAction(rule), rule, millis(), id);
#endif
    }
    // Only refill outside raw acquisition, with no partially received physical press.
    if (storageHealthy() && !store_.idsAvailable() && !experiment && !actionBusy() &&
        capture_.receiverIdle() && !capture_.queued() && api_.accepting() && !api_.uploadActive()) {
      capture_.noteUnavailable();
      gate_.block(nowMs);
      reserving_ = !start(StoreMutation{StoreMutation::Reserve});
      if (!reserving_) storageOk_.store(false);
    }
  }

  char role_;
  char boot_[33]{};
  EspStoreFlash flash_;
  Store store_{flash_, ONE_NODE ? 1 : 2};
  GpioEdgeSource source_;
  CaptureEngine capture_{source_};
  PressGate gate_;
  AcMonitor monitor_;
  finale::CaptureOutput output_{capture_, gate_};
  finale::UsbLines usb_;
#ifdef POLYGLOT_AC_WIRED
  Discard uart_;
#else
  Uart uart_;
#endif
  WizLights lights_;
#ifdef POLYGLOT_AC_REMOTE
  finale::AcControl ac_;
#else
  finale::RadioRuntime radio_;
#endif
  SerialApi api_;
  field::ArmGesture gesture_{{1000, 3000, 5000, 30000, 1000, 600, 30}};
  LightProgress latest_;
  TaskHandle_t worker_ = nullptr;
  std::atomic<SaveState> save_{Idle};
  std::atomic<bool> storageOk_{false};
  StoreMutation mutation_{StoreMutation::Clear};
  const char* writeError_ = nullptr;
  bool reserving_ = false;
  uint64_t saveId_ = 0;
  uint32_t rendered_ = 0, lossCount_ = 0;
  bool oled_ = false, blank_ = false;
};

Node* app = nullptr;
} // namespace

void setup() {
  esp_log_level_set("*", ESP_LOG_NONE);
#ifdef POLYGLOT_B_IR_PIN
  const auto id = hal::readIdentity();
  if (id.role == 'B') {
    digitalWrite(POLYGLOT_B_IR_PIN, LOW);
    pinMode(POLYGLOT_B_IR_PIN, OUTPUT);
  } else {
#ifdef POLYGLOT_AC_REMOTE
    if (id.role != 'A') return;
#else
    return;
#endif
  }
  hal::init(id.role == 'A' || POLYGLOT_B_IR_PIN != board::OLED_RST);
  static Node node(id);
#else
  hal::init();
  static Node node(hal::readIdentity());
#endif
  app = &node;
  node.begin();
}
void loop() {
  if (app) app->loopOnce();
  else delay(50);
}
#endif
