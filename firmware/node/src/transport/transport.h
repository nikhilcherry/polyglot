// Transport interface: moves opaque frames between nodes.
//
// The DriveLink protocol layer talks only to this interface. It never sees RadioLib,
// LoRa parameters or pins, so the same protocol can later run over Wi-Fi, serial or a
// vehicle-computer link by adding another implementation.
//
// Every operation is non-blocking. The link layer's MAC (src/link/mac.*) drives one
// operation at a time:
//   startChannelCheck() -> pollChannelCheck() until not Pending
//   startSend()         -> pollSend() until Done or Failed
// and the transport returns to receiving by itself after each one.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace drivelink::transport {

constexpr size_t MAX_FRAME_SIZE = 255;  // largest frame any transport must carry

enum class Status : uint8_t {
  Ok,
  NotReady,    // begin() not called or failed, or another operation is still running
  TxDisabled,  // transmission blocked by the RF safety gate
  TooLarge,
  HardwareError,
};

const char* statusName(Status s);

// Result of a channel check (listen before talk).
enum class ChannelState : uint8_t {
  Pending,  // check still running
  Free,     // no activity detected. NOT a guarantee: another node may start at the same time
  Busy,     // activity detected (or a reception is in progress)
  Error,    // the check failed; callers should treat it as Busy
};

inline const char* channelStateName(ChannelState s) {
  switch (s) {
    case ChannelState::Pending: return "PENDING";
    case ChannelState::Free:    return "FREE";
    case ChannelState::Busy:    return "BUSY";
    case ChannelState::Error:   return "ERROR";
  }
  return "?";
}

enum class TxProgress : uint8_t {
  Idle,        // no transmission running
  InProgress,
  Done,        // reported once per transmission
  Failed,      // reported once per transmission (hardware error or timeout)
};

// Link-quality figures measured for one received frame. Not every transport has them.
struct LinkQuality {
  bool valid = false;
  float rssiDbm = 0.0f;
  float snrDb = 0.0f;
};

struct RxFrame {
  uint8_t data[MAX_FRAME_SIZE];
  size_t length = 0;
  uint32_t receivedAtMs = 0;
  LinkQuality quality;
  // If receivedAtMs is the time software read a latched frame, the first
  // receipt could have been this much earlier. Exact-timestamp transports use 0.
  uint32_t receiptUncertaintyMs = 0;
};

class Transport {
 public:
  virtual ~Transport() = default;

  virtual Status begin() = 0;
  virtual const char* name() const = 0;
  virtual size_t maxFrameSize() const = 0;

  // Starts transmitting one frame (the bytes are copied). Ok means "on its way", never
  // "delivered". Progress and the end of the transmission are reported by pollSend().
  virtual Status startSend(const uint8_t* data, size_t length) = 0;
  virtual TxProgress pollSend() = 0;

  // Non-blocking. Returns true and fills `out` when a frame that passed the transport's
  // own integrity check (e.g. LoRa CRC) is available. Damaged frames are counted, not returned.
  virtual bool receive(RxFrame& out) = 0;

  // Optional listen-before-talk. Transports without it report Free at once, which turns the
  // MAC into plain random-backoff ALOHA.
  virtual Status startChannelCheck() { return Status::Ok; }
  virtual ChannelState pollChannelCheck() { return ChannelState::Free; }

  // Time the medium is occupied by a frame of `length` bytes, in microseconds. Used for
  // duty-cycle accounting. 0 for transports without a shared-medium airtime concept.
  virtual uint32_t airtimeUs(size_t length) const = 0;

  // Optional transmit power control (for Adaptive Power Control). Transports without it
  // return false. The value is the transport's own notion of power: conducted dBm for LoRa.
  virtual bool setTxPowerDbm(int8_t dbm) { (void)dbm; return false; }
};

}  // namespace drivelink::transport
