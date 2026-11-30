#include "lora_transport.h"

#include <Arduino.h>
#include <RadioLib.h>
#include <SPI.h>

#include "config/radio_config.h"
#include "hardware/board_config.h"

namespace drivelink::transport {

namespace {

namespace rc = radio_config;

SX1262 radio = new Module(board::LORA_NSS, board::LORA_DIO1, board::LORA_RST, board::LORA_BUSY, SPI);

volatile bool dio1Fired = false;
volatile uint32_t dio1AtUs = 0;

void IRAM_ATTR onDio1() {
  dio1AtUs = micros();
  dio1Fired = true;
}

// Continuous RX: DIO1 wakes us for frame received, payload CRC error, header error.
// HEADER_VALID and PREAMBLE_DETECTED are latched (not on DIO1) so a channel check can see
// that a reception is under way.
constexpr RadioLibIrqFlags_t RX_IRQ_FLAGS = RADIOLIB_IRQ_RX_DEFAULT_FLAGS | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED);
constexpr RadioLibIrqFlags_t RX_DIO1_MASK =
    (1UL << RADIOLIB_IRQ_RX_DONE) | (1UL << RADIOLIB_IRQ_CRC_ERR) | (1UL << RADIOLIB_IRQ_HEADER_ERR);

// CAD with exit mode CAD_GOTO_RX: DIO1 fires at CAD_DONE; after a detection the chip
// receives, and DIO1 fires again for RX_DONE / errors / RX timeout.
constexpr RadioLibIrqFlags_t CAD_IRQ_FLAGS = RADIOLIB_IRQ_CAD_DEFAULT_FLAGS | RX_IRQ_FLAGS;
constexpr RadioLibIrqFlags_t CAD_DIO1_MASK =
    (1UL << RADIOLIB_IRQ_CAD_DONE) | RX_DIO1_MASK | (1UL << RADIOLIB_IRQ_TIMEOUT);

constexpr uint8_t cadSymbolsCode(uint8_t symbols) {
  return symbols == 1   ? RADIOLIB_SX126X_CAD_ON_1_SYMB
         : symbols == 2 ? RADIOLIB_SX126X_CAD_ON_2_SYMB
         : symbols == 4 ? RADIOLIB_SX126X_CAD_ON_4_SYMB
         : symbols == 8 ? RADIOLIB_SX126X_CAD_ON_8_SYMB
                        : RADIOLIB_SX126X_CAD_ON_16_SYMB;
}

constexpr uint32_t DIO1_TEST_RX_TIMEOUT_US = 50000;
constexpr uint32_t DIO1_TEST_WAIT_MS = 500;
constexpr uint32_t CAD_TIMEOUT_US = 30000;    // CAD_DONE overdue: give up on this check
constexpr uint32_t ARMED_HOLD_MS = 5;         // free channel must be used within this
constexpr uint32_t RX_IN_PROGRESS_MAX_MS = 150;  // > longest frame (118 ms): stale latch
constexpr uint32_t TX_TIMEOUT_MARGIN_US = 100000;

}  // namespace

const char* statusName(Status s) {
  switch (s) {
    case Status::Ok:            return "OK";
    case Status::NotReady:      return "NOT_READY";
    case Status::TxDisabled:    return "TX_DISABLED";
    case Status::TooLarge:      return "TOO_LARGE";
    case Status::HardwareError: return "HARDWARE_ERROR";
  }
  return "?";
}

const char* LoraTransport::opName() const {
  switch (op_) {
    case Op::Rx:    return "RX";
    case Op::Cad:   return "CAD";
    case Op::CadRx: return "CAD_RX";
    case Op::Armed: return "ARMED";
    case Op::Tx:    return "TX";
  }
  return "?";
}

Status LoraTransport::begin() {
  ready_ = false;
  txPowerDbm_ = rc::TX_POWER_INITIAL_DBM;

  SPI.begin(board::LORA_SCK, board::LORA_MISO, board::LORA_MOSI, board::LORA_NSS);

  // Configures modem, frequency and PA. Does not transmit.
  int16_t state = radio.begin(rc::FREQUENCY_MHZ, rc::BANDWIDTH_KHZ, rc::SPREADING_FACTOR,
                              rc::CODING_RATE_DENOM, rc::SYNC_WORD, rc::TX_POWER_INITIAL_DBM,
                              rc::PREAMBLE_SYMBOLS, board::LORA_TCXO_VOLTAGE, board::LORA_USE_LDO);
  if (state == RADIOLIB_ERR_NONE) state = radio.setDio2AsRfSwitch(board::LORA_DIO2_AS_RF_SWITCH);
  if (state == RADIOLIB_ERR_NONE) state = radio.setCRC(rc::LORA_CRC_ON ? 2 : 0);
  if (state == RADIOLIB_ERR_NONE && rc::RADIO_STANDBY_XOSC) state = radio.setStandbyXOSC(true);
  if (state != RADIOLIB_ERR_NONE) {
    lastError_ = state;
    return Status::HardwareError;
  }
  programmedPowerDbm_ = rc::TX_POWER_INITIAL_DBM;  // radio.begin() programmed it

  radio.setPacketReceivedAction(onDio1);  // the one DIO1 handler for every operation

  dio1Verified_ = verifyDio1();
  if (!dio1Verified_) return Status::HardwareError;

  if (startContinuousReceive() != Status::Ok) return Status::HardwareError;

  ready_ = true;
  return Status::Ok;
}

// Proves the DIO1 interrupt line works, without transmitting: a short single receive
// window must end in an RX-timeout IRQ that arrives on DIO1. (Runs once, at boot.)
bool LoraTransport::verifyDio1() {
  dio1Fired = false;
  int16_t state = radio.startReceive(radio.calculateRxTimeout(DIO1_TEST_RX_TIMEOUT_US),
                                     RADIOLIB_IRQ_RX_DEFAULT_FLAGS,
                                     (1UL << RADIOLIB_IRQ_RX_DONE) | (1UL << RADIOLIB_IRQ_TIMEOUT));
  if (state != RADIOLIB_ERR_NONE) {
    lastError_ = state;
    return false;
  }

  const uint32_t start = millis();
  while (!dio1Fired && millis() - start < DIO1_TEST_WAIT_MS) delay(1);

  const uint32_t irq = radio.getIrqFlags();
  radio.finishReceive();  // clears IRQs, back to standby

  // A real frame arriving inside the window is also a valid DIO1 event.
  return dio1Fired && (irq & (RADIOLIB_SX126X_IRQ_TIMEOUT | RADIOLIB_SX126X_IRQ_RX_DONE));
}

Status LoraTransport::startContinuousReceive() {
  dio1Fired = false;
  rxHeaderActive_ = false;
  rxCheckedAtMs_ = millis();
  const int16_t state = radio.startReceive(RADIOLIB_SX126X_RX_TIMEOUT_INF, RX_IRQ_FLAGS, RX_DIO1_MASK);
  op_ = Op::Rx;
  if (state != RADIOLIB_ERR_NONE) {
    lastError_ = state;
    return Status::HardwareError;
  }
  return Status::Ok;
}

// Recovers from operations whose interrupt never came, or a free channel left unused.
void LoraTransport::serviceTimeouts() {
  if (op_ == Op::Armed && millis() - opStartMs_ > ARMED_HOLD_MS) {
    stats_.armedExpired++;
    startContinuousReceive();
  } else if (op_ == Op::CadRx && !dio1Fired &&
             millis() - opStartMs_ > rc::CAD_RX_TIMEOUT_US / 1000 + 50) {
    stats_.cadRxTimeouts++;
    startContinuousReceive();
  }
}

// True if starting a CAD now would abort a reception. Latched flags older than the longest
// frame are stale (e.g. a false preamble detection) and are cleared.
bool LoraTransport::receptionInProgress() {
  if (dio1Fired) return true;  // a frame (or error) is waiting to be read
  const uint32_t irq = radio.getIrqFlags();
  if (irq & RADIOLIB_SX126X_IRQ_RX_DONE) return true;
  if (irq & RADIOLIB_SX126X_IRQ_HEADER_VALID) {
    const uint32_t now = millis();
    if (!rxHeaderActive_) {
      rxBusySinceMs_ = now;
      rxHeaderActive_ = true;
    }
    if (now - rxBusySinceMs_ < RX_IN_PROGRESS_MAX_MS) return true;
    radio.clearIrqFlags(RADIOLIB_SX126X_IRQ_HEADER_VALID | RADIOLIB_SX126X_IRQ_PREAMBLE_DETECTED);
    rxHeaderActive_ = false;
    return false;
  }
  rxHeaderActive_ = false;
  if (irq & RADIOLIB_SX126X_IRQ_PREAMBLE_DETECTED) {
    // Maybe the start of a frame, maybe a false detection. Clear it and report busy once:
    // if it was real, HEADER_VALID will be latched by the next check.
    radio.clearIrqFlags(RADIOLIB_SX126X_IRQ_PREAMBLE_DETECTED);
    return true;
  }
  return false;
}

Status LoraTransport::startChannelCheck() {
  if (!ready_) return Status::NotReady;
  serviceTimeouts();
  immediateBusy_ = false;
  if (op_ == Op::CadRx) {  // still receiving what the last CAD detected
    stats_.busyRxInProgress++;
    immediateBusy_ = true;
    return Status::Ok;
  }
  if (op_ != Op::Rx) return Status::NotReady;
  if (receptionInProgress()) {
    stats_.busyRxInProgress++;
    immediateBusy_ = true;
    return Status::Ok;
  }

  ChannelScanConfig_t cfg;
  cfg.cad.symNum = cadSymbolsCode(rc::CAD_SYMBOLS);
  cfg.cad.detPeak = rc::CAD_DET_PEAK;
  cfg.cad.detMin = rc::CAD_DET_MIN;
  cfg.cad.exitMode = RADIOLIB_SX126X_CAD_GOTO_RX;
  cfg.cad.timeout = rc::CAD_RX_TIMEOUT_US;
  cfg.cad.irqFlags = CAD_IRQ_FLAGS;
  cfg.cad.irqMask = CAD_DIO1_MASK;

  dio1Fired = false;
  opStartUs_ = micros();
  opStartMs_ = millis();
  const int16_t state = radio.startChannelScan(cfg);
  if (state != RADIOLIB_ERR_NONE) {
    lastError_ = state;
    stats_.cadErrors++;
    startContinuousReceive();
    return Status::HardwareError;
  }
  stats_.cadRuns++;
  op_ = Op::Cad;
  return Status::Ok;
}

ChannelState LoraTransport::pollChannelCheck() {
  if (immediateBusy_) {
    immediateBusy_ = false;
    return ChannelState::Busy;
  }
  if (op_ != Op::Cad) return ChannelState::Error;
  if (!dio1Fired) {
    if (micros() - opStartUs_ <= CAD_TIMEOUT_US) return ChannelState::Pending;
    stats_.cadErrors++;
    startContinuousReceive();
    return ChannelState::Error;
  }
  dio1Fired = false;
  const uint32_t tookUs = dio1AtUs - opStartUs_;
  stats_.cadLastUs = tookUs;
  stats_.cadTotalUs += tookUs;
  if (tookUs > stats_.cadMaxUs) stats_.cadMaxUs = tookUs;

  const uint32_t irq = radio.getIrqFlags();
  if (irq & RADIOLIB_SX126X_IRQ_CAD_DETECTED) {
    // The chip is already in RX for the detected frame. Clear only the CAD flags, so DIO1
    // drops and can rise again for RX_DONE.
    stats_.cadDetected++;
    radio.clearIrqFlags(RADIOLIB_SX126X_IRQ_CAD_DONE | RADIOLIB_SX126X_IRQ_CAD_DETECTED);
    op_ = Op::CadRx;
    opStartMs_ = millis();
    return ChannelState::Busy;
  }
  if (irq & RADIOLIB_SX126X_IRQ_CAD_DONE) {
    stats_.cadFree++;
    op_ = Op::Armed;  // standby; startSend() should follow within ARMED_HOLD_MS
    opStartMs_ = millis();
    return ChannelState::Free;
  }
  stats_.cadErrors++;
  startContinuousReceive();
  return ChannelState::Error;
}

Status LoraTransport::startSend(const uint8_t* data, size_t length) {
  if (length > MAX_FRAME_SIZE) return Status::TooLarge;
  if constexpr (!rc::RF_TX_ENABLED) {
    stats_.txBlocked++;
    return Status::TxDisabled;
  }
  if (!ready_) return Status::NotReady;
  if (op_ != Op::Rx && op_ != Op::Armed) return Status::NotReady;

  int16_t state = op_ == Op::Rx ? radio.standby() : RADIOLIB_ERR_NONE;
  // Reprogram the PA only when APC changed the power (it changes at most once per ping cycle).
  if (state == RADIOLIB_ERR_NONE && txPowerDbm_ != programmedPowerDbm_) {
    state = radio.setOutputPower(txPowerDbm_);
    if (state == RADIOLIB_ERR_NONE) programmedPowerDbm_ = txPowerDbm_;
  }
  if (state == RADIOLIB_ERR_NONE) {
    dio1Fired = false;
    opStartUs_ = micros();
    // = startTransmit(), split so the two halves can be timed: stage writes the buffer and
    // maps TX_DONE to DIO1 (SPI only); launch issues SetTx and waits for the PA ramp.
    RadioModeConfig_t cfg = {};
    cfg.transmit.data = data;
    cfg.transmit.len = length;
    cfg.transmit.addr = 0;
    state = radio.stageMode(RADIOLIB_RADIO_MODE_TX, &cfg);
    stats_.txStageUs = micros() - opStartUs_;
    if (state == RADIOLIB_ERR_NONE) state = radio.launchMode();
    stats_.txStartCallUs = micros() - opStartUs_;
    if (stats_.txStartCallUs > stats_.txStartCallMaxUs) stats_.txStartCallMaxUs = stats_.txStartCallUs;
  }
  if (state != RADIOLIB_ERR_NONE) {
    stats_.txErrors++;
    lastError_ = state;
    startContinuousReceive();  // a deaf node is worse than a failed send
    return Status::HardwareError;
  }
  op_ = Op::Tx;
  txExpectedUs_ = loraAirtimeUs(CONFIGURED_MODULATION, length);
  stats_.txLastPowerDbm = txPowerDbm_;
  return Status::Ok;
}

TxProgress LoraTransport::pollSend() {
  if (op_ != Op::Tx) return TxProgress::Idle;
  if (!dio1Fired) {
    if (micros() - opStartUs_ <= 2 * txExpectedUs_ + TX_TIMEOUT_MARGIN_US) return TxProgress::InProgress;
    stats_.txErrors++;
    stats_.txTimeouts++;
    radio.finishTransmit();
    startContinuousReceive();
    return TxProgress::Failed;
  }
  dio1Fired = false;
  const uint32_t elapsed = dio1AtUs - opStartUs_;
  const uint32_t irq = radio.getIrqFlags();
  radio.finishTransmit();  // clears IRQs, standby
  startContinuousReceive();
  if (!(irq & RADIOLIB_SX126X_IRQ_TX_DONE)) {
    stats_.txErrors++;
    return TxProgress::Failed;
  }
  stats_.txFrames++;
  stats_.txLastMeasuredUs = elapsed;
  stats_.txMeasuredTotalUs += elapsed;
  return TxProgress::Done;
}

bool LoraTransport::receive(RxFrame& out) {
  if (!ready_) return false;
  serviceTimeouts();
  if (op_ != Op::Rx && op_ != Op::CadRx) return false;
  // DIO1 is level-triggered on the chip: if an edge was ever missed, the line stays high and
  // no new edge would come. Treat a high line as an event so the node can never go deaf.
  const uint32_t checkedAtMs = millis();
  if (!dio1Fired && digitalRead(board::LORA_DIO1) == LOW) {
    rxCheckedAtMs_ = checkedAtMs;
    return false;
  }
  dio1Fired = false;

  const bool afterCad = op_ == Op::CadRx;
  const uint32_t irq = radio.getIrqFlags();
  const bool rxDone = irq & RADIOLIB_SX126X_IRQ_RX_DONE;
  if (!rxDone && !(irq & (RADIOLIB_SX126X_IRQ_HEADER_ERR | RADIOLIB_SX126X_IRQ_CRC_ERR))) {
    // CAD -> RX ended in an RX timeout (false detection, or we joined too late).
    if (afterCad) stats_.cadRxTimeouts++;
    startContinuousReceive();
    return false;
  }

  const size_t length = radio.getPacketLength();
  // readData also clears the IRQ flags, so call it even for damaged frames.
  const int16_t state = radio.readData(out.data, length);
  bool ok = false;
  if (!rxDone && (irq & RADIOLIB_SX126X_IRQ_HEADER_ERR)) {
    stats_.rxHeaderErrors++;
  } else if (state == RADIOLIB_ERR_CRC_MISMATCH) {
    stats_.rxCrcErrors++;
  } else if (state != RADIOLIB_ERR_NONE) {
    stats_.rxReadErrors++;
    lastError_ = state;
  } else {
    ok = true;
    out.length = length;
    out.receivedAtMs = millis();
    // A latched RX_DONE may predate this SPI read, including after a stalled
    // loop or delayed ISR. Only a confirmed clear line bounds its age.
    out.receiptUncertaintyMs = out.receivedAtMs - rxCheckedAtMs_;
    out.quality.valid = true;
    out.quality.rssiDbm = radio.getRSSI();
    out.quality.snrDb = radio.getSNR();
    stats_.rxFrames++;
    if (afterCad) stats_.cadRxFrames++;
  }
  // A single RX (after CAD) ends in standby: resume continuous receive. In continuous RX
  // the chip is still listening; only the latch timer needs resetting.
  if (afterCad) {
    startContinuousReceive();
  } else {
    rxHeaderActive_ = false;
    rxCheckedAtMs_ = checkedAtMs;
  }
  return ok;
}

bool LoraTransport::setTxPowerDbm(int8_t dbm) {
  if (dbm > rc::TX_POWER_MAX_DBM) dbm = rc::TX_POWER_MAX_DBM;
  if (dbm < rc::TX_POWER_MIN_DBM) dbm = rc::TX_POWER_MIN_DBM;
  txPowerDbm_ = dbm;
  return true;
}

uint32_t LoraTransport::radioLibAirtimeUs(size_t length) {
  return static_cast<uint32_t>(radio.getTimeOnAir(length));
}

float LoraTransport::channelRssiDbm() {
  if (!ready_ || op_ != Op::Rx) return 0.0f;
  return radio.getRSSI(false);
}

}  // namespace drivelink::transport
