#pragma once
// Copy locally to firmware/node/include/secrets.h (gitignored).
// A and B use the same nonzero installation epoch. The storage provisioning
// procedure verifies and persists it separately. Zero disables automation.
#define POLYGLOT_INSTALLATION_EPOCH 0u

// false = join the supplied external Wi-Fi. true = explicitly host a WPA2 AP.
// AP uses 192.168.4.1/24. A person must provision the bulbs onto that network.
#define POLYGLOT_WIZ_AP false
#define POLYGLOT_WIZ_SSID ""
#define POLYGLOT_WIZ_PASSWORD ""

// Supply up to three comma-terminated {"12 hex MAC digits", "owned IPv4"} pairs.
// Use DHCP reservations or stable private addresses. Direct getPilot verifies
// each address belongs to its enrolled MAC before any setPilot is sent.
// An empty list disables Wi-Fi and bulb work.
#define POLYGLOT_WIZ_PEERS
