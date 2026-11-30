// LoRa implementation of the Transport interface, for the SX1262 via RadioLib.
// All RF parameters come from include/config/radio_config.h.
//
// Non-blocking. The radio is always in exactly one of these operations:
//   RX        continuous receive (the resting state)
//   CAD       channel activity detection running (listen before talk)
//   CAD_RX    CAD detected a frame; the chip went straight to RX to receive it
//   ARMED     CAD found the channel free; standby, waiting a few ms for startSend()
//   TX        transmitting
// Every operation ends back in RX. One DIO1 interrupt flag serves all of them; its meaning
// depends on the current operation. Each poll call returns immediately.
//
// Channel check = (1) is a reception already in progress? (latched HEADER_VALID or
// PREAMBLE_DETECTED, or a received frame not yet read) -> Busy without CAD, because
// starting CAD would abort that reception; otherwise (2) a 4-symbol CAD.
#pragma once

#include "transport.h"
#include "transport/lora_airtime.h"
#include "transport/lora_modulation.h"

namespace drivelink::transport {

struct LoraStats {
  uint32_t rxFrames = 0;       // frames that passed the LoRa CRC
  uint32_t rxCrcErrors = 0;    // payload CRC failures
  uint32_t rxHeaderErrors = 0; // damaged LoRa headers
  uint32_t rxReadErrors = 0;   // SPI/driver errors while reading a frame
  uint32_t txFrames = 0;
  uint32_t txBlocked = 0;      // startSend() calls rejected by the RF safety gate
  uint32_t txErrors = 0;       // RadioLib errors while starting, or no TX_DONE
  uint32_t txTimeouts = 0;     // subset of txErrors: TX_DONE never arrived
  uint32_t txLastMeasuredUs = 0;   // startTransmit() call -> TX_DONE interrupt
  uint64_t txMeasuredTotalUs = 0;  // sum of the above, since boot
  int8_t txLastPowerDbm = 0;       // conducted power programmed for the last frame
  uint32_t txStartCallUs = 0;      // duration of the last startTransmit() call (SPI + PA ramp):
  uint32_t txStartCallMaxUs = 0;   // RF comes on at its end, so this delays the preamble
  uint32_t txStageUs = 0;          // of which: staging (buffer write, packet/IRQ params)
  // Channel checks
  uint32_t cadRuns = 0;
  uint32_t cadFree = 0;
  uint32_t cadDetected = 0;        // CAD saw LoRa activity
  uint32_t cadErrors = 0;
  uint32_t busyRxInProgress = 0;   // check answered Busy without CAD: a reception was running
  uint32_t cadRxFrames = 0;        // frames received through the CAD -> RX handover
  uint32_t cadRxTimeouts = 0;      // CAD detection that yielded no frame (false alarm/late)
  uint32_t armedExpired = 0;       // free channel not used within ARMED_HOLD_MS
  uint32_t cadLastUs = 0;
  uint32_t cadMaxUs = 0;
  uint64_t cadTotalUs = 0;
};

class LoraTransport : public Transport {
 public:
  Status begin() override;
  const char* name() const override { return "LoRa/SX1262"; }
  size_t maxFrameSize() const override { return MAX_FRAME_SIZE; }
  Status startSend(const uint8_t* data, size_t length) override;
  TxProgress pollSend() override;
  bool receive(RxFrame& out) override;
  Status startChannelCheck() override;
  ChannelState pollChannelCheck() override;
  // What the duty-cycle limiter is charged: datasheet airtime plus the measured
  // transmit overhead allowance (radio_config::TX_OVERHEAD_ALLOWANCE_US).
  uint32_t airtimeUs(size_t length) const override {
    return loraAirtimeUs(CONFIGURED_MODULATION, length) + radio_config::TX_OVERHEAD_ALLOWANCE_US;
  }
  // Records the APC-requested conducted power, clamped to the configured range. It is
  // programmed into the radio just before each transmission.
  bool setTxPowerDbm(int8_t dbm) override;
  int8_t txPowerDbm() const { return txPowerDbm_; }

  // ---- LoRa-specific diagnostics (not part of the Transport interface) ----
  bool ready() const { return ready_; }
  int16_t lastRadioError() const { return lastError_; }
  bool dio1Verified() const { return dio1Verified_; }
  const LoraStats& stats() const { return stats_; }
  const char* opName() const;
  // Instantaneous channel RSSI while listening, i.e. the local noise/interference floor.
  // Only meaningful in RX; returns 0 otherwise.
  float channelRssiDbm();
  // RadioLib's own airtime figure for the configured modem, for cross-checking ours.
  uint32_t radioLibAirtimeUs(size_t length);

 private:
  enum class Op : uint8_t { Rx, Cad, CadRx, Armed, Tx };

  bool verifyDio1();
  Status startContinuousReceive();
  void serviceTimeouts();
  bool receptionInProgress();

  bool ready_ = false;
  bool dio1Verified_ = false;
  int16_t lastError_ = 0;
  int8_t txPowerDbm_ = 0;
  int8_t programmedPowerDbm_ = 0;  // what the PA is currently set to
  Op op_ = Op::Rx;
  uint32_t opStartUs_ = 0;
  uint32_t opStartMs_ = 0;
  uint32_t txExpectedUs_ = 0;
  bool rxHeaderActive_ = false;
  uint32_t rxBusySinceMs_ = 0;
  uint32_t rxCheckedAtMs_ = 0;
  bool immediateBusy_ = false;
  LoraStats stats_;
};

}  // namespace drivelink::transport
