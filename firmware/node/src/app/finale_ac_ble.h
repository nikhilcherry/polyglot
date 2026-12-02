#pragma once

#include <cstddef>

namespace finale {
// Begin advertising "Polyglot AC A" or "Polyglot AC B" once the GATT service is ready.
bool beginAcBle(char role);

// Called by pollAcBle on the main thread for an authenticated command. Responses
// fit in one notification at the default ATT MTU (20 bytes plus a C terminator).
using AcBleHandler = void (*)(const char* command, char* response, size_t capacity);
void pollAcBle(AcBleHandler handle);
void publishAcBle(const char* text);
}  // namespace finale
