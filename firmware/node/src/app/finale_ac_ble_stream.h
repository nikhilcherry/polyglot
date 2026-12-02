// Bounded newline framing and ATT indication accounting; called under the BLE session lock.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace finale {
template<size_t RequestSize, size_t ReplySize>
class AcBleStream {
 public:
  static constexpr size_t chunkSize = 20;
  // A write is accepted atomically, including when one ATT packet ends several lines.
  bool append(const uint8_t* bytes, size_t count) {
    size_t lines = 0;
    for (size_t n = 0; n < count; ++n) lines += bytes[n] == '\n';
    if (lines > rxDepth - rxCount_) return false;
    for (size_t n = 0; n < count; ++n) {
      if (bytes[n] == '\n') {
        auto& frame = rx_[(rxHead_ + rxCount_) % rxDepth];
        frame.size = invalid_ ? 0 : partialSize_;
        std::memcpy(frame.data, partial_, frame.size);
        ++rxCount_;
        partialSize_ = 0;
        invalid_ = false;
      } else if (bytes[n] == 0 || partialSize_ == RequestSize) {
        invalid_ = true;  // drain the entire invalid line before reporting parse error
      } else if (!invalid_) {
        partial_[partialSize_++] = static_cast<char>(bytes[n]);
      }
    }
    return true;
  }

  bool take(char (&out)[RequestSize+1], size_t& size) {
    if (!rxCount_ || !canReply()) return false;
    const auto& frame = rx_[rxHead_];
    size = frame.size;
    std::memcpy(out, frame.data, size);
    out[size] = 0;
    rxHead_ = (rxHead_+1) % rxDepth;
    --rxCount_;
    return true;
  }
  bool canReply() const { return txCount_ < txDepth; }
  bool reply(const char* text, size_t n) {
    if (!canReply() || !n || n > ReplySize) return false;
    auto& frame = tx_[(txHead_ + txCount_) % txDepth];
    std::memcpy(frame.data, text, n);
    frame.data[n] = '\n';
    frame.size = n+1;
    ++txCount_;
    return true;
  }
  size_t next(uint8_t (&chunk)[chunkSize]) {
    if (!txCount_ || inFlight_) return 0;
    const auto& frame = tx_[txHead_];
    inFlight_ = std::min(chunkSize, frame.size - offset_);
    std::memcpy(chunk, frame.data + offset_, inFlight_);
    return inFlight_;
  }
  // A local send refusal means the stack did not queue this chunk.
  void refused() { inFlight_ = 0; }
  void confirmed() {
    if (!inFlight_) return;
    offset_ += inFlight_;
    inFlight_ = 0;
    if (offset_ == tx_[txHead_].size) {
      offset_ = 0;
      --txCount_;
      txHead_ = (txHead_+1) % txDepth;
    }
  }
  void reset() {
    partialSize_ = rxHead_ = rxCount_ = txHead_ = txCount_ = offset_ = inFlight_ = 0;
    invalid_ = false;
  }

 private:
  static constexpr size_t rxDepth = 3, txDepth = 2;
  template<size_t N> struct Frame { size_t size = 0; char data[N]; };
  Frame<RequestSize> rx_[rxDepth];
  Frame<ReplySize+1> tx_[txDepth];
  char partial_[RequestSize];
  size_t partialSize_ = 0, rxHead_ = 0, rxCount_ = 0, txHead_ = 0, txCount_ = 0, offset_ = 0, inFlight_ = 0;
  bool invalid_ = false;
};
}  // namespace finale
