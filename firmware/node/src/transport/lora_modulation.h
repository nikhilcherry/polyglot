// The LoRa modulation actually configured (from radio_config.h), as one value, so the
// radio driver and the airtime/duty-cycle budget can never disagree.
#pragma once

#include "config/radio_config.h"
#include "transport/lora_airtime.h"

namespace drivelink::transport {

constexpr LoraModulation CONFIGURED_MODULATION{
    radio_config::SPREADING_FACTOR,
    static_cast<uint32_t>(radio_config::BANDWIDTH_KHZ * 1000.0f),
    radio_config::CODING_RATE_DENOM,
    radio_config::PREAMBLE_SYMBOLS,
    radio_config::LORA_EXPLICIT_HEADER,
    radio_config::LORA_CRC_ON,
    radio_config::LORA_LDRO,
};

}  // namespace drivelink::transport
