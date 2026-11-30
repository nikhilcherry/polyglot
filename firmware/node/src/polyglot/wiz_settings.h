#pragma once
#include <cstdint>
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef POLYGLOT_INSTALLATION_EPOCH
#define POLYGLOT_INSTALLATION_EPOCH 0u
#endif
#ifndef POLYGLOT_WIZ_AP
#define POLYGLOT_WIZ_AP false
#endif
#ifndef POLYGLOT_WIZ_SSID
#define POLYGLOT_WIZ_SSID ""
#endif
#ifndef POLYGLOT_WIZ_PASSWORD
#define POLYGLOT_WIZ_PASSWORD ""
#endif
#ifndef POLYGLOT_WIZ_PEERS
#define POLYGLOT_WIZ_PEERS
#endif

namespace polyglot {
constexpr uint32_t wizInstallationEpoch() { return POLYGLOT_INSTALLATION_EPOCH; }
}
