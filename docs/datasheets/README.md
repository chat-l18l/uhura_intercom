# Datasheet-archief (offline naslag)

Alle fabrikantdocumenten waarop het UHURA-ontwerp steunt, zodat studenten en
ontwikkelaars **niets online hoeven op te zoeken**. Elke registerwaarde,
timing of pinkeuze in `docs/DESIGN_*.md` en in de code moet terug te vinden zijn
in een van deze bestanden. Voeg bij elk nieuw onderdeel ook de datasheet hier toe.

> **Auteursrecht:** de documenten blijven eigendom van hun fabrikant (Texas
> Instruments, Espressif, TDK InvenSense, Microchip, Sonocotta/Seeed). Ze staan hier
> ongewijzigd, uitsluitend als naslag bij dit project. Kijk voor de nieuwste revisie
> bij de bron-URL.

Opgehaald op **2026-12-05**. De SHA-256-prefix laat zien dat het bestand niet stilletjes
is vervangen (`sha256sum docs/datasheets/*.pdf`).

## Audio-versterker

| Bestand | Document | Bron | SHA-256 (prefix) |
|---|---|---|---|
| `ti_tas5805m_datasheet_slaseh5d.pdf` | TI **TAS5805M** 23-W Class-D stereo versterker, SLASEH5D (Rev. D, nov. 2020), 102 p. | <https://www.ti.com/lit/ds/symlink/tas5805m.pdf> | `001ebd5f50705442` |

**Belangrijkste secties voor Stap B2 (`src/platform/esp32/amp_tas5805m.c`):**
- §7.5.2 *Slave Address*, tabel 7-5: de ADR-pin kiest `0x2C..0x2F`. De Louder H9 geeft **`0x2D`**.
- §7.5.3.1 *Startup Procedures* en figuur 7-14: PDN# hoog, ≥ 5 ms, I²S-klokken, **Hi-Z met DSP aan**, ≥ 5 ms, Play.
- §7.5.3.2 *Shutdown Procedures*: Hi-Z of PDN# laag, ≥ 6 ms.
- §7.6.1 *Register Maps* (Book 0 / Page 0):
  - `RESET_CTRL 0x01` (RST_MOD bit 4, RST_CONTROL_REG bit 0).
  - `DEVICE_CTRL_2 0x03` (DIS_DSP bit 4, MUTE bit 3, CTRL_STATE bits 1:0).
  - `SAP_CTRL1 0x33` (reset 24-bit I²S).
  - `FS_MON 0x37` (`1001` = 48 kHz) en `BCK_MON 0x38` (BCLK-ratio).
  - `CLKDET_STATUS 0x39`.
  - `DIG_VOL_CTL 0x4C` (`0x30` = 0 dB, −0,5 dB per stap, `0xFF` = mute).
  - `DIG_VOL_CTRL2 0x4E` (soft ramp).
  - `AUTO_MUTE_CTRL/TIME 0x50/0x51`.
  - `ADR_PIN_CTRL/CONFIG 0x60/0x61`: na reset is ADR/FAULT# een **ingang**. FAULTZ-uitgang vraagt `0x61 = 0x0B` + `0x60 = 0x01`.
  - **`DIE_ID 0x67` (reset = `0h`)**.
  - `POWER_STATE 0x68`.
  - `CHAN_FAULT/GLOBAL_FAULT1/2/OT_WARNING 0x70..0x73`.
  - `FAULT_CLEAR 0x78`.

## Microcontroller (ESP32-WROVER-IE op de Louder H9)

| Bestand | Document | Bron | SHA-256 (prefix) |
|---|---|---|---|
| `espressif_esp32_datasheet_en.pdf` | ESP32 Series Datasheet v5.3, 78 p. | <https://www.espressif.com/sites/default/files/documentation/esp32_datasheet_en.pdf> | `a7917e6b47528c9d` |
| `espressif_esp32-wrover-e_wrover-ie_datasheet_en.pdf` | ESP32-WROVER-E / -IE module datasheet v2.4 (GPIO16/17 = PSRAM!) | <https://www.espressif.com/sites/default/files/documentation/esp32-wrover-e_esp32-wrover-ie_datasheet_en.pdf> | `611e8506f352225e` |
| `espressif_esp32_technical_reference_manual_en.pdf` | ESP32 Technical Reference Manual v5.9, 791 p. | <https://www.espressif.com/sites/default/files/documentation/esp32_technical_reference_manual_en.pdf> | `1007b90e6fafc165` |

**Relevante TRM-hoofdstukken:**
- Hfst. 7 *Reset and Clock* (p. 165): APLL als exacte 48 kHz I²S-klok.
- Hfst. 21 *I2C Controller* (p. 389).
- Hfst. 22 *I2S Controller* (p. 415): full-duplex, DMA.
- Hfst. 31 *On-Chip Sensors / ADC* (p. 744): `VDD_ADC` op GPIO36.

## Board (Sonocotta Louder-ESP32)

| Bestand | Document | Bron | SHA-256 (prefix) |
|---|---|---|---|
| `sonocotta_louder_esp32_h9_schematic.pdf` | Louder-ESP32 **Rev H9** schema (2 bladen): de basis voor de pinout in `DESIGN_ESP32_BRINGUP.md` §1.1 | Sonocotta (open hardware), github.com/sonocotta/esp32-audio-dock | `3d13abfc9745d68f` |
| `sonocotta_louder_esp32_h9_pcb.pdf` | Louder-ESP32 Rev H9 PCB-layout | idem | `090486581fd3e46a` |
| `seeed_louder_esp32_users_manual_en.pdf` | User's Manual Louder/Loud/HiFi-ESP32 (algemene productfamilie, **niet** specifiek H9) | Seeed Studio productpagina | `fcbf84d43909fbcd` |

## Gepland voor Stap B3 (microfoon & knoppen)

| Bestand | Document | Bron | SHA-256 (prefix) |
|---|---|---|---|
| `tdk_ics-43434_datasheet.pdf` | TDK InvenSense **ICS-43434** I²S MEMS-microfoon, DS-000069 v1.2, 21 p. | Mirror: <https://cdn.sparkfun.com/assets/a/9/c/9/1/DS-000069-ICS-43434-v1.2.pdf> (TDK-link verwijst naar productpagina) | `6f87312bec5078ae` |
| `microchip_mcp23017_datasheet.pdf` | Microchip **MCP23017/MCP23S17** 16-bit I/O-expander, **DS20001952D** (Rev. D, juni 2022). Vervangt Rev. C (2016). **Let op:** sinds Rev. D zijn **GPA7 en GPB7 "Output only"** bij de MCP23017 (tabel 2-1 en §3.5.1). | <https://ww1.microchip.com/downloads/aemDocuments/documents/APID/ProductDocuments/DataSheets/MCP23017-Data-Sheet-DS20001952.pdf> | `63cb5f2bec44434c` |

## Stap B5: knoppenpaneel en LEDs

| Bestand | Document | Bron | SHA-256 (prefix) |
|---|---|---|---|
| `worldsemi_ws2812b_datasheet.pdf` | Worldsemi **WS2812B** adresseerbare RGB-LED, 5 p. Voeding 3,5–5,3 V, DIN V<sub>IH</sub> = 0,7·V<sub>DD</sub>, bitvolgorde **GRB**, MSB eerst, T0H 0,4 µs / T1H 0,8 µs / T0L 0,85 µs / T1L 0,45 µs (±150 ns), reset > 50 µs. | Mirror: <https://cdn-shop.adafruit.com/datasheets/WS2812B.pdf> | `670517e400d01f76` |
| `ti_sn74ahct1g125_datasheet.pdf` | TI **SN74AHCT1G125** enkele buffer, SCLS378P (rev. maart 2024), 10 p. TTL-ingang (V<sub>IH</sub> = 2 V bij V<sub>CC</sub> = 5 V): niveau-omzetter 3,3 V → 5 V voor de WS2812-datalijn (§8.1). | <https://www.ti.com/lit/ds/symlink/sn74ahct1g125.pdf> | `564b239f73ff629f` |

Nieuwere WS2812B-varianten (zoals "V5") vragen een langere reset-pauze dan > 50 µs. De
firmware gebruikt daarom 300 µs; dat voldoet aan beide. Gebruik je een andere variant (WS2812D-F8,
PL9823, SK6812), voeg dan eerst die datasheet toe en controleer bitvolgorde en timing.

**Ontbreekt nog:** de **INMP441**-datasheet (TDK). De oude TDK-URL werkt niet meer, en een
betrouwbare kopie van de fabrikant is niet gevonden. De ICS-43434 is de opvolger met
hetzelfde I²S-formaat. Voeg de INMP441 toe zodra er een fabrikantkopie is.
