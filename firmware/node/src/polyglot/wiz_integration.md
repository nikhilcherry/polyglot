# WiZ local light adapter

On B, or on A in the explicit one-node backup, own a single `polyglot::WizLights` from `polyglot/wiz_esp.h`. Call `begin()` once in setup. Forward the four methods of `LightServices` with the same names and signatures. `bulbsReady() const` reads cached Wi-Fi events. The link's regular `pollBulbs(id, now)` drives the transaction. `stopBulbs(id)` closes its socket. The link owns durable request admission, replay protection and the startup quarantine.

Both nodes can read `polyglot::wizInstallationEpoch()` from `polyglot/wiz_settings.h` without initializing Wi-Fi. Copy `firmware/node/include/secrets.example.h` to the ignored `secrets.h` in the same directory for a physical installation. Select the network and list one to three operator-owned MAC/IPv4 pairs with stable DHCP reservations. The adapter requires a private, on-link unicast address for each peer. The default empty list and zero epoch disable the adapter.

External mode joins the configured SSID. Explicit AP mode uses 192.168.4.1/24 and requires an 8–63 byte passphrase. A person must separately join the bulbs to the chosen network. The software never changes bulb network settings.

## What a confirmation covers

* Each action starts with unicast `getPilot` to each configured address at UDP port 38899. The source address, port, method, expected MAC, boolean state and any echoed numeric ID must match. All configured bulbs must answer before any write.
* A separate socket sends at most one direct `setPilot` per bulb with the requested boolean state. A positive acknowledgment from each bulb is required. A correlated rejection or missing acknowledgment yields an unconfirmed result. Some bulb firmware may require a signed command and will be unsupported.
* A third socket sends fresh `getPilot` requests. Only the expected boolean state from every corresponding bulb confirms the action. Queries get at most three sends per phase per peer. The overall deadline is 2000 ms. Each poll receives at most one datagram and sends at most one. Cancellation stops further sends. A partial write, rejected command or lost reply can leave the group in mixed or unknown states.
* The numeric WiZ ID is the low 32-bit counter of the durable FIRE ID. A peer that echoes the ID must keep doing so in subsequent phases. For counters 1–16384 the three source ports are unique within an installation, across reboots. At higher counters all peers must echo the ID, beginning with discovery, before writes can proceed. Reserved and skipped counter values count toward that limit. Replacing a whole installation resets the WiZ counter namespace. Shut down the old controller and clear old network/bulb UDP state before using a new epoch with overlapping counters.
* A Wi-Fi transition invalidates work already in progress, even if connectivity recovers between polls. A new action can start after a two-second stable interval. No application queue resubmits a previous action. A datagram already handed to the network may still reach a bulb.

## Verification

`python3 -m pytest -q tests/wiz_native` builds the same C++ transaction with the host compiler and emulates three independent bulbs on 127.0.0.1. Tests include ID echo, no-ID firmware, delayed and duplicate replies, wrong or missing state, source, port and method mismatches, rejection, restart, cancellation and deadline behavior.

Station/AP association, actual WiZ command compatibility, bulb readback reliability, driver timing alongside LoRa, real network packet delivery and internet-off operation all require human bench tests. Source checks and MAC matching establish consistency on a trusted local network. WiZ UDP does not authenticate a device or protect against a hostile peer impersonating it.
