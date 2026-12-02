# Connected Polyglot bench, 1 December 2026

Measured in the local ac-control working tree based on commit 5c61797. The bench had one CP2102 USB bridge. Its existing hardware daemon served the two-node build on loopback port 8770.

## Hardware observations before the receive-only revision

Seven read-only AC status requests over 42 seconds took 26.7–45.3 ms, with a median of 28.0 ms. The local receiver reported the Coolix code for 22°C. A Chromium session read that receiver status through the stage page.

A fresh stdio MCP client read six hardware status routes successfully on that earlier build. Rule drift included `node_storage_unavailable`, and the rule list was empty. Appliance response, paired radio delivery and bulb readback require separate physical observations.

## Receive-only host on the connected bench

The transmit repeat stopped, and the replacement daemon reconnected to the CP2102 by its stable USB device name. The laptop runs it as the transient user service `polyglot-bench.service` on port 8770, using the existing `data/bench` history. Use `systemctl --user status polyglot-bench` to inspect this session. Its node inventory identified the two-node build with unprovisioned rule storage and execution disabled. A fresh MCP process advertised 14 tools and successfully read the receiver, experiment, prediction, signals, rules and recent activity. The HTTP router exposed only GET and HEAD for AC observations. The three former AC mutation paths all rejected MCP requests.

The existing hardware journal retained all nine rows from the external remote capture. Their sequence numbers, timestamps, loss and overflow fields matched the recording. The native receiver decoded the 24°C Coolix frame as `0xB2BF40`. Passive observation works independently of provisioning. A physical bulb outcome still requires a paired installation and a bulb readback.

## Local before-and-after measurements

| Workload | Before | After | Scope |
|---|---:|---:|---|
| Deliver 1,000 queued events to the host consumer | 6.35 ms | 1.17 ms | Median across 35 local bursts |
| Extra asyncio notification tasks per 1,000 events | 1,000 | 0 | Shared simulator and USB dispatch code |
| Dashboard snapshot with 250 captures of 1,001 timings each | 19.13 ms | 0.99 ms | Median of 21 reads against temporary SQLite storage |
| Hidden capture rows and byte cells with two journal checks | 20 | 0 | Chromium stage rehearsal |
| Hardware-counter snapshots for 1,000 idle receiver polls | 3,000 | 1,000 | Host instrumentation of production C++ |
| OLED page writes in ten seconds of unchanged status | 320 | 0 | Instrumented driver calls. Initial and changed frames still sent eight pages |
| Unused IR library objects per production build | 84 | 0 | PlatformIO build directories and link maps |

The journal keeps display metadata for the selected experiment. Prediction and confirmation continue to read the original timings. Narrow HTTP reads for activity, rules, predictions and signals skip capture history.

## Receive-only verification

The complete local check passed with 584 Python and host tests, 152 DriveLink cases, matching published per-encoder counts and 82 exact predictions plus 14 abstentions on the 96-target sealed corpus. The two-node, one-node and configured compile-only firmware builds passed. The compile-only build uses its own output directory, preserving the production binaries for installation.

The connected board kept its installed firmware throughout these checks. The host accepts its older status reply and returns just the receiver fields. The installation on the physical board is recorded below.

## USB disconnect recovery

When the CP2102 disappeared from this laptop, the hardware dashboard retained the experiment’s one capture and marked the session invalid with reason `disconnected`. The daemon continued retrying the stable USB path.

A separate Linux pseudoterminal test used the production pyserial transport and a simulated peer with unprovisioned storage. The test removed the port during an experiment, waited through a reconnect attempt, then recreated the same path. In that run the host reconciled the node in 1.55 seconds, preserved the original capture, closed the interrupted session and served a fresh read-only AC status. The USB adapter subsequently reappeared and the board identity was verified.

## Node A firmware installation

On reconnection the chip reported factory MAC `e8:3d:c1:e2:b7:0c`. Its application boot banner identified a standalone repeating IR transmitter. The laptop saved and checksummed the full 8 MiB flash before installation. The old filesystem region was entirely erased. The update wrote the partition table at `0x8000` and the 463,584-byte receive-only application at `0x10000`. Independent flash verification matched both files before reboot. The application SHA-256 was `b9f51697b8ad1736a0c3faec6b28e0399f65438ae916d0e9b103aa75cec9c2cb`.

A serial probe showed that the board could miss the first handshake during boot. The host now deasserts DTR and RTS and allows 1.5 seconds for startup on physical serial connections. After reboot the hardware daemon established its session, read the two-node build and successfully queried the receiver. Its first read showed zero captures. Rule storage reported `unprovisioned` and execution was disabled.

## Second USB adapter and Node B's IR test

Both connected CP2102 bridges advertised USB serial `0001`. Adding the second bridge moved the shared by-ID link to `ttyUSB1`. The bench daemon now opens A through `/dev/serial/by-path/pci-0000:00:14.0-usb-0:4:1.0-port0`. The second bridge appeared at USB port `0:2`. These paths identify sockets on this laptop. A hardware status read on A succeeded after the change.

The two optional B images accept an active-high transmitter driver. `polyglot_b_ir21` uses GPIO21 and holds the OLED in reset at idle. `polyglot_b_ir5` uses GPIO5 and runs the usual display. Both check B's enrolled identity at startup. GPIO21 is the Heltec V3 OLED reset line, and the standard firmware drives it high during setup. [Heltec pin map](https://resource.heltec.cn/download/WiFi_LoRa_32_V3/datasheet/HTIT-WB32LA_V3.2.pdf#page=6)

To check the optical path on an installed B image, use B's own USB console at 115200 baud. Send `STATUS` followed by a newline and check the pin and readiness. Aim B's emitter at A's receiver, then send `PROBE` followed by a newline. Each accepted command queues one 38 kHz pattern. A clean reception adds one capture with 23 timings, comprising twelve 600 µs marks separated by alternating 900 and 1500 µs spaces. The receiver's read-only `GET /api/ac` shows the capture count and last timing count. A capture trace can distinguish the pattern if other IR sources are present.

Both optional images compiled. A host test fed the actual B command parser and waveform into A's production capture and decoder. Each accepted probe produced the expected 23 timings with zero capture loss. Startup, status queries and blocked sends emitted zero pulses in this test.

Before uploading B, 41 read-only queries sampled A over 18.9 seconds. Its count increased by 12 and each new capture was observed. Their timing counts ranged from 63 to 91 and the Coolix decoder reported no state. A's ambient capture rate makes a count increase alone insufficient to identify B's probe.

The laptop's Wi-Fi hotspot was running on channel 36 at 5180 MHz, with four stations attached. One read-only WiZ `getPilot` broadcast on that hotspot yielded zero valid responses. This hotspot would need a 2.4 GHz configuration for the ESP32-S3 to join. The current A installation reported unprovisioned storage, and the bench had no verified WiZ peer settings. [ESP32-S3 Wi-Fi specifications](https://www.espressif.com/en/products/socs/esp32-s3/)

The subsequent repository check passed 586 Python and host cases, 152 DriveLink native cases, the public and sealed prediction checks, the stock two-node and one-node builds, and the configured compile-only build. A read-only Chromium session on the hardware dashboard verified its instructions for recovering the interrupted experiment.

## Node B installation and physical optical test

The second USB socket reported the enrolled B factory MAC `e8:3d:c1:e2:b3:58` and an 8 MiB ESP32-S3 flash. A full pre-install backup matched the device flash digest. The existing bootloader already matched the target. The installer wrote the partition table at `0x8000` and the 471,600-byte application at `0x10000`. A separate flash verification matched both files, then rebooted B. The installed application SHA-256 was `147d3b86b30cb00ef21c956d4292bb6b9538a04a0b532016a99e7b6b308e9abd`.

B’s USB console reported `B IR GPIO21 READY | Set installation epoch`. While B was in the bootloader, A’s physical capture count stayed at 3030 during a four-second baseline. After installation, three individually acknowledged `PROBE` commands produced successive counts of 3031, 3032 and 3033. A reported 23 timings for each new capture. The run verified the optical path using A’s capture count and timing count. Radio pairing and physical WiZ state readback remain pending.

## Review scope

Three engineering agents worked on the host, firmware and browser. A further 208 independent local model reviewers each selected and read a source excerpt from one nonempty implementation or test file. The local reviews covered 129 files under firmware, 44 under tests, 27 in the Python package, six scripts, the launcher and the browser JavaScript. Measurements and passing regression checks provide the evidence for the changes above.
