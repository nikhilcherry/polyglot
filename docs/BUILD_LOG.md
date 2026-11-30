# Polyglot build log

## November 30, 2026, before the event

Nikhil supplied `START_STATUS=PREBUILD_ALLOWED` and reported CodeRIT permission for pre-event work. No event start has been recorded. AI coding tools were used for the finale work. Git records the actual dates.

The starting Polyglot commit was `be44fe231d2015117ede7bb737beff86fd90109a`. It contained a Python daemon, a simulated hub, MCP tools, a browser page, an offline parser, six tests and a legacy ESP32 sketch. Those six tests passed on Linux before changes.

Shreyas Rajshekar contributed the DriveLink baseline and IR bring-up sketches from [lora_](https://github.com/shreyasrajshekar/lora_/tree/18e9c933dff5b6d67c181e9e89c03803650aeed7). The local firmware/node copy includes DriveLink source, settings, docs, tests and tools. The separate 02_ir_rx_dump sketch is the reference for recording import. That revision contains no WiZ sketch or repository license file.

The unchanged prediction experiment was already present in the separate whackiest-2026 folder, which is not a Git checkout. Its raw.txt contains software-generated IR timings. The real recordings folder was empty at the start check.

The original experiment reproduced 304 right, 0 wrong, 144 abstentions with three taught temperatures at 4% jitter. Of 60 synthetic encoders, 56 were usable and 38 had all intermediate predictions right. Five-temperature in-range runs gave 228/0/108 at 4%, 228/0/114 with receiver bias, 222/0/114 at 8%, and 85/11/240 at 12% (right/wrong/abstained). The out-of-range-inclusive run gave two wrong. Each of three wrong-label controls abstained 336 times. These are baseline results for the pre-existing scripts.

The initial outdoor-tool test collection in the original Python environment failed because matplotlib was missing. A separate Python environment for finale checks includes this dependency. PlatformIO Core 6.1.19 has its own environment.

The unchanged DriveLink environment built under the firmware lock with two jobs. PlatformIO reported 27,664/327,680 bytes RAM and 358,669/3,342,336 bytes flash. All 101 imported DriveLink source and support files matched the pinned upstream checkout before integration. The radio_config.h digest was 8d50d8ed31549ad01f5995dde922d1aa0df1bc630ca0cb142c0c80b81be6d161. Both original Polyglot tests and DriveLink outdoor-tool tests were run in the new isolated Python environment with matplotlib installed. All 89 passed with fake boards.

The compatibility environment compiled the link-only probe with IRremoteESP8266 2.8.6, ArduinoJson 7.4.2, Arduino WiFi 2.0.0, RadioLib 7.8.1 and U8g2 2.36.18. Build exit 0, RAM 27,768 bytes and flash 432,521 bytes. No upload or hardware interaction. DriveLink native baseline tests passed 152/152 across 12 suites under the build lock. The host compiler reported pre-existing snprintf format truncation warnings in field_format.cpp.

Supplemental baseline run using the original robust.py run function, fixed seed 1, three taught temperatures and 8% jitter returned 56 usable encoders, 37 all-right, 296 right, 0 wrong and 152 abstentions within the taught range.

The WiZ adapter targets explicit on/off using the open local UDP methods. The pywizlight implementation documents newer firmware that requires signed commands. The team's actual bulb firmware still needs a bench result. An unsupported bulb must produce an error or unconfirmed outcome. [Pinned pywizlight implementation](https://github.com/sbidy/pywizlight/blob/19e607afe0eb6db1473602639e194d691234d4fd/pywizlight/bulb.py#L568-L575)

Before merging the first builder wave, the lead tested the stopped working copies together in a scratch directory. The simulator's default remote produced two complete parts for untaught 25°C that matched the prediction. A Python-generated 124-byte matcher was parsed by real host C++. All eleven frames (18–28°C) agreed between languages. The matcher accepted 18–23 and ignored separate mode, fan and power-off variants. This used a scratch-only correction to one strict host compiler diagnostic. The final merged source still needs the same checks.

An independent preliminary evaluator fed the stopped solver two jittered training captures per temperature and scored the saved predictions against nominal synthetic frames. Of 61 generator names, one had no training data; 60 contributed to each denominator. Three temperatures at 4% gave 270 right, 0 wrong and 210 abstentions. Five at 4% gave 208/0/152 with and without 80 µs mark/space bias. At 8%, all 480 three-temperature targets and all 360 five-temperature targets abstained. At 12% all 360 five-temperature targets abstained for each of seeds 1, 2 and 3. The two-press and timing-quality checks reduce coverage. These observations are preliminary; the frozen final evaluator must report exact, wrong, abstained and unusable by encoder.

The merged Group 1 components cross-compiled in the scratch build using the prior DriveLink entry point. The image used 27,896 bytes of reported RAM and 361,197 bytes of flash. This check compiled the receive, matching and transport components but did not exercise a composed finale application.

The lead added a single USB line writer to the board integration. A host C++ test holds a list reply behind its first raw frame, forces short and zero-byte writes, then checks the ordered reply, capture-loss notification, action progress and second raw frame using the Python wire validator. One test passed with both C++ and Python involved. The final board application still needs both builds and the full simulation gate.

The simulated Sony call button originally supplied a decoded name alongside a single burst. The real C++ decoder rejected its raw timings. A new cross-language test reproduced this as `none` for an expected `SONY 12 2704`. The simulator now emits the bits in acquisition order and two identical frames per press. The C++ test then passed and all 24 simulated-hub tests passed. No physical Sony remote has been checked.

The board integration checkpoint (commit subject “Compose the final receiver, USB, storage, radio and WiZ services”) compiled the public default configuration with the ESP32-S3 toolchain and one locked PlatformIO build at a time. Two-node used 80,280 bytes RAM and 459,349 bytes flash. One-node used 80,280 bytes RAM and 450,473 bytes flash. These are link-time sizes for blank settings. Human-measured free heap and configured-image sizes remain separate. The C++ loop attaches the receiver on A, binds flash saves to request IDs on B, and serializes radio events, USB replies and received frames. Provisioning requires a human gesture on an enrolled board with an erased partition.

The original six core tests referenced removed RF433 capture, raw IR transmission, servo actions and a spoken announcement. The finale equivalents retain request validation, refusal of changing or unsupported codes, repeat suppression, name-constrained parsing, a human-approved end-to-end save and denial of tokenless approval. The end-to-end test cold-boots from the independent node directory before pressing the taught button. Parser integration remains pending until the MCP branch lands.
