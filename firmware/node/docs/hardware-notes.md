# Hardware notes: Phase 0 board identification

Status: **both boards verified electronically.** Both are marked **HTIT-WB32LAF**, and the box
says **863~928 MHz** (high-band variant), as reported by the user on 2026-11-05.

## 0. Measured results

| Check | Board 1 (2026-11-05, COM4) | Board 2 (2026-11-05, COM4) |
|---|---|---|
| USB-serial | CP2102 (`VID_10C4&PID_EA60`); needs the Silicon Labs CP210x driver on Windows | Same |
| `esptool flash_id` | **ESP32-S3 rev v0.2**, WiFi+BLE, 40 MHz crystal, **8 MB** quad flash, flash manufacturer 0x20 / device 0x4017 | Same: ESP32-S3 rev v0.2, 40 MHz crystal, 8 MB flash, 0x20 / 0x4017 |
| MAC / node ID candidate | `E8:3D:C1:E2:B7:0C` / `C1E2B70C` | `E8:3D:C1:E2:B3:58` / `C1E2B358` |
| PSRAM | none | none |
| OLED | ACKs at I2C **0x3C** on SDA 17 / SCL 18 after powering Vext (GPIO36 LOW) and pulsing RST (GPIO21) | ACK at 0x3C |
| Radio | SX126x register 0x0320 returns **`SX1261 V2D 2D02`** using NSS 8, SCK 9, MOSI 10, MISO 11, RST 12, BUSY 13. This confirms the **SX126x family** and the SPI/RST/BUSY pins. | `SX1261 V2D 2D02` |

These results match a Heltec WiFi LoRa 32 V3 and **rule out** the listing's "ESP32 LX6 +
SX1278" description. The version string reads "SX1261" on SX1262 parts too, so
SX1261 vs SX1262 still needs the chip marking.

**Stage P1.2 radio bring-up (2026-11-05, both boards, receive only):**
- RadioLib 7.8.1 `SX1262::begin()` returns 0 at 866.0 MHz / BW 125 / SF7 / CR 4/5, with a
  1.8 V TCXO on DIO3, DIO2 as RF switch and the DC-DC regulator. A successful begin is good
  but indirect evidence that the TCXO setting is right. We have not tested whether it fails
  without one.
- **DIO1 (GPIO14) verified:** a 50 ms single-receive window raises its RX-timeout IRQ on DIO1.
- DIO2 RF-switch control only matters for TX, so it can't be verified until the first transmission.
- Idle channel RSSI at 866 MHz on the bench: node A about -95 to -97 dBm, node B about -98 to
  -107 dBm. Node A's higher reading may be local interference (PC/USB nearby). Watch it.
- No foreign LoRa frames (sync word 0x12) were received in the first 25 s.

## 1. What the Robocraze listing actually says

Source: the listing's Shopify product data (SKU `TIFCC0151`, variant `40868202578073`),
pulled on 2026-11-05.

| Item | Listing text | Listing photos / pinout image | Assessment |
|---|---|---|---|
| Manufacturer | Not named ("Robocraze" is the seller) | Back silkscreen: **HELTEC AUTOMATION**, `www.heltec.cn`, `WiFi_LoRa_32_V3`; front: `V3` | The photos show a **Heltec WiFi LoRa 32 V3** |
| MCU | "ESP32 ... Tensilica LX6 dual-core" | The pinout labels GPIO33–48, GPIO43/44 as U0TXD/U0RXD, and FSPI/SUBSPI names. These only fit an **ESP32-S3**. | Text and photos **conflict**. Heltec V3 uses an ESP32-S3FN8 (LX7). |
| LoRa radio | Text says "SX1278"; the URL slug says "sx1276" | Heltec V3 uses an **SX1262** | **Three-way conflict.** SX126x and SX127x have different SPI command sets and pins (BUSY/DIO1 vs DIO0), so code for one will not run on the other. |
| RF band | "433MHz–510MHz" | Back has two checkboxes: `HTIT-WB32LA` / `HTIT-WB32LAF` | Heltec's V3 spec table lists 470–510 MHz and 863–928 MHz. Its product options also list 433 MHz. The fitted band is **unknown**. |
| TX power | "+20 dBm" | — | Heltec says 21±1 dBm. Either way this is far above the Indian 433 MHz limit (see the RF notes). |
| Flash | "32MB" | — | Heltec V3 has 8 MB (ESP32-S3**FN8**). "32MB" is probably a Mbit/MB mix-up or copied text. |
| USB-serial | CP2102 | Pinout: GPIO43/44 → CP2102_RX/TX | Consistent |
| OLED | 0.96", blue | 0.96" display; `OLED_RST` on GPIO21 | Heltec: 128×64. Controller probably SSD1306 (I2C 0x3C), not yet verified. |
| Antenna | Not stated | IPEX/U.FL pigtail to SMA bulkhead, plus a stubby SMA whip | The antenna's tuned band is unknown |
| Battery | "lithium battery charging" | 2-pin JST-type connector on the back | Heltec: SH1.25-2 |

**Conclusion:** the listing text was probably copied from an older ESP32 + SX1278 board
(TTGO/Heltec V2 style). The photos show a Heltec V3, but the boards that arrived may
match neither. The physical boards decide.

## 0a. Open: SX1261 or SX1262? (Q-HW-1). Needs a physical check

Software cannot tell them apart. Both return the version string `SX1261 V2D 2D02`, and no
register identifies the PA variant. It matters because:
- **SX1262:** high-power PA, -9...+22 dBm. This is what the firmware assumes (`SX1262` class,
  `RADIOLIB_SX126X_PA_CONFIG_SX1262`).
- **SX1261:** low-power PA, -17...+15 dBm. Driving it with the SX1262 PA configuration gives
  wrong output power, which breaks the APC calibration and makes the ERP estimate invalid.

**How to check (each board):** on the **back** of the board, the radio is the **smaller**
square QFN, about 4x4 mm, below the large ESP32-S3 chip and next to the small crystal/TCXO.
Read the top line of its laser marking with a phone macro shot or a magnifier, in angled
light. It reads `SX1262` or `SX1261`, followed by a date/lot code. Send the photo or the text.

## 2. Pin map *if* the boards are Heltec WiFi LoRa 32 V3

From Heltec's V3 pinout image (on the listing), with LoRa SPI pins cross-checked
against ESPHome and RadioLib V3 configs. **Not yet verified on our boards.** These
values are in `include/hardware/board_config.h`.

| Function | GPIO | Notes |
|---|---|---|
| LoRa NSS (CS) | 8 | |
| LoRa SCK | 9 | |
| LoRa MOSI | 10 | |
| LoRa MISO | 11 | |
| LoRa RST | 12 | |
| LoRa BUSY | 13 | SX126x only (SX127x has no BUSY) |
| LoRa DIO1 | 14 | SX126x IRQ line (SX127x uses DIO0) |
| OLED SDA | 17 | |
| OLED SCL | 18 | |
| OLED RST | 21 | |
| Vext control | 36 | Drive LOW to power Vext (OLED supply) |
| LED | 35 | White LED |
| VBAT read | 1 | ADC, enabled through ADC_Ctrl GPIO37. The polarity is reported to differ between V3 revisions, so it is not used yet. |
| PRG button | 0 | Boot strap pin |
| UART0 | 43 / 44 | To the CP2102 |

## 3. Open questions

1. Is the ESP32 an S3? (`esptool chip_id` answers this; see the README.)
2. Which radio is fitted? SX1262 or SX127x? (The probe reads the SX126x version string.)
3. ~~Which RF band?~~ **Resolved:** both boards are LAF and the box says 863–928 MHz. That `LAF`
   means high band is inferred from this box label, not from Heltec documentation.
4. Hardware revision: V3, V3.1 or V3.2? (Vext and battery-ADC details differ.)
5. Does the radio use a crystal or a TCXO? (This matters for very narrow LoRa bandwidths.)
6. What band is the supplied antenna made for? (Assumed to be 868/915 MHz to match the box; not verified.)
7. OLED controller: SSD1306 or SH1106?

## 4. Physical inspection checklist (send photos or readings)

For **each** of the two boards:

- [ ] Clear, well-lit photo of the **front** and the **back**, plus close-ups of all
      text near the chips.
- [ ] **Back silkscreen:** Is it Heltec? Exact board name and version text (V3 / V3.1 / V3.2)?
- [ ] **Which checkbox is marked:** `HTIT-WB32LA` or `HTIT-WB32LAF`?
- [ ] **Radio chip marking:** on the V3 this is the smaller square QFN below the large one.
      Read all text (e.g. `SX1262` plus a date code). If the board has a metal-can RF module
      instead, read its label (e.g. `Ra-02`, `RFM9x`).
- [ ] **Crystal/oscillator** next to the radio chip: all printed text.
- [ ] **Large QFN** (MCU): all printed text.
- [ ] **Any frequency sticker or printing** on the board, bag, box or antenna
      (e.g. "433", "470", "868", "915").
- [ ] **Antenna:** any marking, plus its length in mm.
- [ ] Also run the two software checks in the README and paste the output.
