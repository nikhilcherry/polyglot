// LoRa time-on-air calculation. constexpr, so budgets can be checked at compile time.
//
// Formula: SX1261/2 datasheet section 6.1.4 (identical to SX127x for SF7..12):
//   Tsym  = 2^SF / BW
//   Nsym  = Npreamble + 4.25 + 8 + ceil(max(8*PL + 16*CRC - 4*SF + 8 + 20*H, 0) / (4*(SF - 2*LDRO))) * CR
//   (SF5/6: 6.25 instead of 4.25, and no "+8" inside the ceil)
// where CR is the coding-rate denominator (5..8) and H = 1 for explicit header.
// Cross-checked at boot against RadioLib's SX126x::getTimeOnAir().
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace drivelink::transport {

struct LoraModulation {
  uint8_t spreadingFactor;
  uint32_t bandwidthHz;
  uint8_t codingRateDenom;  // 5..8 for 4/5..4/8
  uint16_t preambleSymbols;
  bool explicitHeader;
  bool crc;
  bool lowDataRateOptimize;
};

// Time on air in microseconds for `payloadBytes` LoRa payload bytes (the DriveLink frame).
constexpr uint32_t loraAirtimeUs(const LoraModulation& m, size_t payloadBytes) {
  const uint64_t symbolNs = (uint64_t{1} << m.spreadingFactor) * 1000000000ull / m.bandwidthHz;
  const bool sf56 = m.spreadingFactor == 5 || m.spreadingFactor == 6;
  const int64_t numerator = 8 * static_cast<int64_t>(payloadBytes) + (m.crc ? 16 : 0) -
                            4 * static_cast<int64_t>(m.spreadingFactor) + (sf56 ? 0 : 8) +
                            (m.explicitHeader ? 20 : 0);
  const int64_t divisor = 4 * (static_cast<int64_t>(m.spreadingFactor) - (m.lowDataRateOptimize ? 2 : 0));
  const int64_t codedBlocks = numerator > 0 ? (numerator + divisor - 1) / divisor : 0;
  // Work in quarter-symbols so the 4.25 / 6.25 constants stay exact.
  const uint64_t quarterSymbols = (static_cast<uint64_t>(m.preambleSymbols) + 8) * 4 +
                                  (sf56 ? 25 : 17) +
                                  static_cast<uint64_t>(codedBlocks) * m.codingRateDenom * 4;
  return static_cast<uint32_t>(symbolNs * quarterSymbols / 4 / 1000);
}

}  // namespace drivelink::transport
