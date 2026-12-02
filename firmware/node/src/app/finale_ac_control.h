#pragma once
#if defined(POLYGLOT_AC_REMOTE) && defined(ARDUINO)
#include <Arduino.h>
#include <atomic>
#include "app/finale_ac_radio.h"
#include "app/finale_ac_sender.h"
#include "polyglot/ac_ir.h"

namespace finale {
class AcControl final : private AcRadioServices {
 public:
  AcControl(uint32_t nodeId, char role) : role_(role), radio_(nodeId, *this) {}
  void begin();
  void tick();
  bool irBusy() const { return job_.load() != Job::Idle; }
  const char* readiness() const;
  void setMonitor(const polyglot::AcMonitor* monitor) { monitor_ = monitor; }
#ifdef POLYGLOT_A_IR_PIN
  uint32_t emissions() const { return emissions_; }
  bool emitterArmed() const { return armed_; }
#endif
  int repeatTemperature() const { return radio_.textRepeat().temperature(); }
  uint32_t receivedFromB() const { return radio_.textRepeat().received(); }

 private:
#ifdef POLYGLOT_A_IR_PIN
  void pollRepeatIr();
  bool armed_ = false;
  uint32_t emissions_ = 0;
#endif
  enum class Job { Idle, Running, Done };
  bool startIr(int command) override;
  int pollIr(int& setpoint) override;
  int currentSetpoint() const override { return setpoint_; }
  const polyglot::AcMonitor* monitor_ = nullptr;  // A's IR receiver
  static void worker(void* arg);
  void handle(const char* command, char* reply, size_t capacity);
  void publish(const char* text);
#ifdef POLYGLOT_AC_WIRED
  void pollUsb();
#ifdef POLYGLOT_IR_BRIDGE
  bool bridgeCommand(const char* line);
#endif
  // Standalone mode on the LoRa sender, by board. The host maps boards to left/right. -1 silent, 0 off, 17..30 cool. Saved, and resumed at power-up.
  bool setAuto(int nodeA, int nodeB);
  void applyAuto(int nodeA, int nodeB);
  void pollAuto();
  void pollStopButton();
  bool autoActive() const { return autoA_ >= 0 || autoB_ >= 0; }
  int autoA_ = -1, autoB_ = -1;
  bool autoJob_ = false, buttonReleased_ = false, buttonDown_ = false;
  uint32_t autoSent_ = 0, lastAutoMs_ = 0, buttonSince_ = 0;
#else
  static void handleBle(const char* command, char* reply, size_t capacity);
#endif
  static AcControl* active_;
  const char role_;
  AcRadio radio_;
  TaskHandle_t worker_ = nullptr;
  std::atomic<Job> job_{Job::Idle};
  int requested_ = 0, setpoint_ = 0;
  polyglot::ac_sender::Result result_ = polyglot::ac_sender::Result::Unavailable;
  bool bleReady_ = false, waitingRelay_ = false, waitingLocal_ = false;
};
}
#endif
