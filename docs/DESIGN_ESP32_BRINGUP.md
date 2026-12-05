# Ontwerp: Multi-Board ESP32 Architectuur & Stapsgewijze Hardware Bring-up (`Fase 2b`)

> **Actuele Status (2026-12-05 — B2 ✅, B3 ✅, B4 ✅ (identiteit, Wi-Fi, live intercom, welzijnsoproep A4.4); B5a ✅ (core knoppenpaneel + WS2812-LEDs), B5b + B5c gebouwd en zonder paneel getest; hardwaretests A5.0–A5.10 volgen (wifi + gesoldeerd paneel)):**
> - **Voltooid (`Stap B1 ✅`):** Multi-board ESP-IDF v6.1 architectuur (`firmware/esp32/` + `src/platform/esp32/`), zero-VLA/zero-`malloc` Fixed-Point `Opus 1.5.2` + *Monocypher* integratie, `VDD_ADC` (`GPIO36`) USB-C voedingsbewaking en real-time `20 ms` benchmark zijn **op het fysieke Sonocotta Louder-ESP32 H9 board (`COM8`) geflasht en 100% geslaagd** (`RX: 3,48 ms / 17,3%`, `TX: 11,96 ms / 59,7%`, `203 KB` vrije DMA-SRAM, `3,38 MB` vrije PSRAM).
> - **Stap B2a ✅ (2026-12-05):** I²S0 full-duplex klok (APLL, `auto_clear`) loopt vóór `PDN#`, `TAS5805M` gevonden op **`0x2D`**, `DIE_ID = 0x00`, reset-defaults bevestigd, `DEEP SLEEP`, nul faults, en **bewezen dat `GPIO33` (`PDN#`) de chip echt uitschakelt**. Zie [Stap B2a resultaten](#stap-b2a--resultaten-op-hardware-2026-12-05).
> - **Stap B2b ✅ (2026-12-05):** datasheet-conforme start (§7.5.3.1: Hi-Z → 5 ms → FAULTZ-pin → volume → `FAULT_CLEAR` → Play), `POWER_STATE = PLAY`, `FS_MON` 48 kHz, BCLK-ratio 64, `DIG_VOL 0x60` (−24 dB USB-C-plafond), 0 faults, eerste `440 Hz`-toon als 50/50 blokken zonder onderbreking. Zie [Stap B2b resultaten](#stap-b2b--resultaten-op-hardware-2026-12-05).
> - **Stap B2c ✅ (2026-12-05):** UART-menu (`[c]` chime via core `DuplexGate`, `[4]`, `[+]`/`[-]`, `[m]`, `[f]`, `[x]`, `[r]`), core-chime met 5 ms fades (ook Linux/Win11), volume nooit boven USB-C-plafond, **A2.4 bewezen**: geïnjecteerde I²C-fout → Hi-Z + `PDN#` laag zonder reboot, `[r]` herstart naar Play. Zie [Stap B2c resultaten](#stap-b2c--resultaten-op-hardware-2026-12-05).
> - **Stap B3 (2026-12-05):** beide microfoons (U7 links + U8 rechts) automatisch gedetecteerd via GPIO13 pull-down, capture 0 overruns, opnemen/afspelen 100/100 frames, Opus-loopback op het B4-profiel: encode gem. **7,4 ms**, decode **2,7 ms**, **85 B**/pakket. Zie [Stap B3 resultaten](#stap-b3--resultaten-op-hardware-2026-12-05). `MCP23017`-poller uitgesteld tot de expander is gesoldeerd.
> - **Volgende stap bij hervatten (`Stap B4`):** NVS-identiteit, Wi-Fi, `LAN_BEACON` en live `'UHUR'` v2-spraak met Windows 11 en Linux.

Dit document specificeert de modulaire **Multi-Board ESP32-architectuur** (`firmware/esp32/` + `src/platform/esp32/`) en het veilige, **stapsgewijze bring-up plan (`Stap B1 t/m B4`)** voor het UHURA-intercomsysteem.

Als **eerste fysieke bring-up board** gebruiken we het aanwezige **Sonocotta Louder-ESP32 (Revisie H9)** board (gedocumenteerd in `ESP32_audio_Jarvis/hardware/louder_esp32/sonocotta/2610-louder-esp32-h9-schematic.pdf`), terwijl de softwarelaag vanaf dag één zo is opgebouwd dat een later definitief UHURA-intercomboard (bijv. `ESP32-S3` met losse DAC, `ICS-43434`/`INMP441` microfoon en `MCP23017` knoppenpaneel) als een los **Board Profile** wordt toegevoegd zónder wijzigingen aan `src/core/` of de overige ESP32-submodules.

Alle keuzes voldoen strikt aan [AGENTS.md](../AGENTS.md) (NASA Power of 10, `0` `malloc` in `core/`, `_Owned`/`_Loaned`, Strong Types, Parameter Object Pattern en de **SRAM vs. PSRAM scheiding** uit Kritieke Systeeminvariant #3).

---

## 1. Geverifieerde Hardware-Feiten: Sonocotta Louder-ESP32 (Rev H9)

Uit rechtstreekse inspectie van het **Rev H9 schema** ([`docs/datasheets/sonocotta_louder_esp32_h9_schematic.pdf`](datasheets/sonocotta_louder_esp32_h9_schematic.pdf), blad 1 & 2; TAS5805M-registers: [`ti_tas5805m_datasheet_slaseh5d.pdf`](datasheets/ti_tas5805m_datasheet_slaseh5d.pdf)) en het hardwaredossier in `ESP32_audio_Jarvis` volgen deze exacte feiten en randvoorwaarden:

### 1.1 Pinout- & Bus-Tabel (`ESP32-WROVER-IE (8MB)` — `U1`)

| Functie | Netlabel (H9 Schema) | ESP32 GPIO | Richting / Hardware-Details op Print | Kritieke Randvoorwaarde in Firmware |
|---|---|---|---|---|
| **MCU & Geheugen** | `U1` | `GPIO16`, `GPIO17` (`NC`) | `ESP32-WROVER-IE (8MB)` (Xtensa LX6 dual-core, 3.3V Quad PSRAM) | **NOOIT** `GPIO16`/`17` aanraken (intern PSRAM CS/CLK). `4 MB` PSRAM gemapt op `0x3F800000`. |
| **Wi-Fi Antenne** | `IPEX` (`U1`) | — | **ESP32-WROVER-IE heeft GEEN PCB-antenne**, alleen een IPEX/U.FL-connector voor een externe 2,4 GHz-antenne (datasheet `espressif_esp32-wrover-e_wrover-ie_datasheet_en.pdf`: "ESP32-WROVER-IE with a connector for an external antenna") | **Altijd een 2,4 GHz-antenne aansluiten** vóór Wi-Fi-gebruik. Zonder antenne ziet de scan (`[S]`) hooguit één heel zwak netwerk (gemeten: 1 netwerk op −87 dBm). |
| **USB-C Console** | `MCU_TX` / `MCU_RX` | `GPIO1` / `GPIO3` | `CH340C` (`U4`) met DTR/RTS auto-reset (`Q1`/`Q2`) | Standaard `UART0` console & flash op `115200` / `921600` baud. |
| **I²S Bit Clock** | `I2S_CLK` | **`GPIO26`** | Via `R5` (`100 Ω`) naar `TAS5805M` pin 7 (`SCLK`) én `MIC HDR` (`U7`/`U8`) | **Gedeelde klok** voor zowel versterker als microfoons: continu `64×fs` (`3,072 MHz` bij `48 kHz`) laten draaien! |
| **I²S Word Select** | `I2S_WS` | **`GPIO25`** | Via `R4` (`100 Ω`) naar `TAS5805M` pin 6 (`LRCLK`) én `MIC HDR` (`U7`/`U8`) | **Gedeelde LRCLK** (`48 kHz`, standaard Philips I²S, `2 × 32-bit` slots). |
| **I²S Speaker Out** | `I2S_DATA` | **`GPIO22`** | Via `R7` (`100 Ω`) naar `TAS5805M` pin 8 (`SDIN`) | BTL Class-D uitgangen op `U10`/`U11` — **nooit** luidsprekerklemmen aan `GND` hangen! |
| **I²S Mic Data In** | `I2S_DAT_IN` | **`GPIO13`** | Verbonden met `MIC HDR` `U7` (Links, `LR=GND`) & `U8` (Rechts, `LR=3V3`) | Op huidig exemplaar nog **onbestukt** → firmware ondersteunt zowel live I²S-MEMS als synthetische `440 Hz` TX-testtoon! |
| **I²C Data (Gedeeld)** | `I2C_DATA` | **`GPIO21`** | `TAS5805M` pin 10 (`SDA`) + externe aftakking (`MCP23017` / OLED) | **Let op:** H9-schema toont **géén** pull-up weerstanden op `SDA`/`SCL` op de print zelf → interne pull-ups aanzetten bij kale print; pull-ups verifiëren bij externe modules. |
| **I²C Clock (Gedeeld)**| `I2C_CLK` | **`GPIO27`** | `TAS5805M` pin 11 (`SCL`) + externe aftakking (`MCP23017` / OLED) | Één centrale eigenaar (`I2cBus_Owned`), start op veilige `100 kHz` (optioneel `400 kHz`). |
| **Amp Power-Down** | `AMP_PWDN` | **`GPIO33`** | `TAS5805M` pin 12 (`PDN#`) met **`R9` (`10 kΩ`) pull-down naar `GND`** | Print houdt versterker bij reset/flashen fysiek stil (`LOW`). Pas `HIGH` sturen **nádat** stabiele I²S-klok loopt! |
| **Amp Fault Input** | `AMP_FAULT` | **`GPIO34`** | `TAS5805M` pin 3 (`ADR/FAULT#`) met **`R10` (`10 kΩ`) pull-up naar `3V3`** | `GPIO34` is **input-only zonder interne pull-up** (`GPIO_PULLUP_DISABLE` instellen). Actief-laag bij overstroom/DC/klokfout. |
| **Voedingsspanning** | `VDD_ADC` | **`GPIO36`** | `SENSOR_VP` (`ADC1_CH0`): `180 kΩ` (`R11`) / `20 kΩ` (`R12`) = **1:10 deler** op `VDD` + `100 nF` (`C43`) | Nieuw vanaf Rev H9! Meet of board op **alleen USB-C (`~4,7 V`)** of **12 V adapter (`~12,0 V`)** draait → automatische volumebegrenzing op USB-C! |
| **Onboard Knop** | `GPIO0` (`SW4`) | **`GPIO0`** | Tactile drukknop `SW4` naar `GND` met `R23` (`10 kΩ`) naar `3V3` | Direct bruikbaar als **Push-to-Talk knop** tijdens bring-up zonder enige externe bedrading! |
| **RGB LED Header** | `RGB_LED` (`H2`) | `GPIO12` | 3-pins header (`3V3`, `GPIO12`, `GND`) | **Strapping-pin `MTDI`!** Tijdens boot nooit extern hoog trekken (anders schakelt flash naar `1,8 V`). Alleen ná boot als output gebruiken of onbezet laten. |
| **Ethernet (W5500)** | `USR-ES1` (`U5`) | `SPI: 18/19/23`, `CS: 5`, `RST: 14`, `INT: 35` | Onboard W5500 SPI-Ethernetmodule | Bij Wi-Fi gebruik `GPIO5` (`SPI_CS0`) hoog houden en `GPIO14` (`LAN_RST`) gedefinieerd houden zodat de SPI-bus rustig is. |
| **30p OLED & IR** | `FPC3` / `IR1` | `CS1: 15, DC: 4, RES: 32` / `IR: 39` | Onbezet in eerste intercom-opzet | Pinnen ongemoeid laten (`High-Z`). |

### 1.2 Kritieke Inschakelvolgorde van de TI `TAS5805M` (Pop-Vrij & Zonder NACKs)

De `TAS5805M` heeft een interne DSP/PLL die zijn systeemklok direct uit `SCLK` (`BCLK`) afleidt (geen `MCLK` nodig). Volgens het TI-datablad negeert of verwerpt de chip DSP/Play-configuraties als de I²S-klok nog niet stabiel draait bij het verlaten van Power-Down:

```mermaid
sequenceDiagram
    participant MCU as ESP32-WROVER-IE
    participant I2S as I2S0 (GPIO26/25/22)
    participant AMP as TAS5805M (GPIO33 + I2C)

    Note over MCU,AMP: 0. Koude start: R9 (10k) houdt PDN# (GPIO33) fysiek LOW (stil)
    MCU->>MCU: Meet VDD_ADC op GPIO36 (~4.7V = USB-C cap, ~12V = normaal)
    MCU->>I2S: 1. Start I2S0 Full-Duplex (48 kHz, 2x32-bit, BCLK=3.072 MHz) met 0-samples
    MCU->>MCU: Wacht 10 ms (stabiele BCLK/LRCLK)
    MCU->>AMP: 2. Zet GPIO33 (PDN#) -> HIGH
    MCU->>MCU: Wacht 15 ms (t_startup >= 5 ms, ADR/FAULT# strap sample)
    MCU->>AMP: 3. I2C Scan & Verify (0x2C..0x2F; H9 = 0x2D), lees DIE_ID (0x67) = 0x00
    MCU->>AMP: 4. Book 0 / Page 0 -> RESET_CTRL (0x01) = 0x11 (DSP + Reg reset), wacht 5 ms
    MCU->>AMP: 5. DEVICE_CTRL_2 (0x03) = 0x02 (Hi-Z) + veilige DIG_VOL_CTL (0x4C)
    MCU->>AMP: 6. FAULT_CLEAR (0x78) = 0x80 (wis opstart-klokvlaggen)
    MCU->>AMP: 7. DEVICE_CTRL_2 (0x03) = 0x03 (Play — pas zodra audio actief is!)
```

---

## 2. Multi-Board Software-Architectuur (`boards/` Profielen)

Om nu veilig op de **Louder-ESP32 H9** te starten en later moeiteloos over te stappen op een **eigen UHURA-intercomboard** (bijv. `ESP32-S3` met een simpele I²C-loze `MAX98357A` / `PCM5102A` DAC of andere codec, losse MEMS-microfoon en `MCP23017` knoppen/LED-matrix), splitsen we de ESP32-code in **drie strikt gescheiden lagen** zonder `#ifdef`-spaghetti in de applicatielogica:

```text
uhura_intercom/
├── include/
│   ├── core/                              # 100% ongewijzigd! (Linux + Win11 + ESP32)
│   └── platform/esp32/
│       ├── board_profile.h                # Strong Types + BoardDescriptor + Amp/Control contracts
│       ├── i2c_bus_esp32.h                # Eén centrale eigenaar van de gedeelde I2C-bus
│       ├── audio_i2s_esp32.h              # I2S0 Full-Duplex DMA <-> SpscPcmRing_Owned (SRAM)
│       ├── amp_tas5805m.h                 # TAS5805M driver (gebruikt door Louder-ESP32)
│       ├── control_esp32.h                # GPIO0 + UART CLI + optionele MCP23017 poller
│       ├── identity_nvs_esp32.h           # NVS opslag van NodeKeypair_Owned + esp_fill_random()
│       └── net_lwip_esp32.h               # Wi-Fi STA + LwIP UDP (4710 LAN_BEACON + 4711 Unicast)
├── src/
│   ├── core/                              # 100% hergebruikt zonder kopieerwerk!
│   └── platform/esp32/
│       ├── boards/
│       │   ├── board_louder_esp32_h9.c    # Board #1: Sonocotta Louder-ESP32 Rev H9 (nu!)
│       │   └── board_uhura_custom_proto.c # Board #2: Toekomstig eigen intercom-board (skelet)
│       ├── i2c_bus_esp32.c
│       ├── amp_tas5805m.c
│       ├── audio_i2s_esp32.c
│       ├── control_esp32.c
│       ├── identity_nvs_esp32.c
│       ├── net_lwip_esp32.c
│       └── main_esp32.c                   # Kiest via Kconfig tussen Bring-up B1/B2/B3 of B4 App
└── firmware/esp32/                        # Zelfstandig ESP-IDF project (raakt host-CMake NIET!)
    ├── CMakeLists.txt
    ├── partitions.csv                     # NVS + dual OTA / factory layout
    ├── sdkconfig.defaults                 # Gedeelde UHURA ESP-IDF defaults (C23, lwIP, Wi-Fi, 1kHz)
    ├── boards/
    │   ├── louder_esp32_h9.defaults       # Target=esp32, 8MB Flash, 8MB Quad PSRAM (EXT_RAM_BSS)
    │   └── uhura_custom_s3.defaults       # Target=esp32s3, Octal/Quad PSRAM (voor later board)
    └── components/
        ├── libopus/                       # Opus 1.5.2 Fixed-Point (-DFIXED_POINT=1, 0 malloc)
        ├── uhura_core/                    # Verwijst direct naar ../../../../src/core/*.c
        └── uhura_esp32_hal/               # Verwijst naar ../../../../src/platform/esp32/*.c + Kconfig
```

### 2.1 Waarom deze tweelaagse Board-scheiding zo schoon werkt

1. **Host-builds blijven 100% onaangeraakt (< 2 seconden):** De root [CMakeLists.txt](../CMakeLists.txt) voor Linux (`pixi run test`) en Windows 11 (`pixi run build-win`) merkt niets van `firmware/esp32/`. Tegelijk compileert `firmware/esp32/` exact dezelfde bronbestanden uit `src/core/` zonder één enkel gekopieerd bestand.
2. **Meerdere boards tegelijk gebouwd naast elkaar:** Elk board bouwt via `pixi.toml`-taken in zijn eigen map (`firmware/esp32/build-louder_esp32` vs. `firmware/esp32/build-custom_s3`):
   - `pixi run esp-build-louder` → bouwt voor **Sonocotta Louder-ESP32 H9** (`ESP32-WROVER-IE`).
   - Later: `pixi run esp-build-custom` → bouwt voor je nieuwe board, zonder dat de Louder-build gewist wordt.
3. **Geen `#ifdef` oerwoud in drivers:** De I²S-driver, NVS-identiteit en netwerkstack vragen hun pinnen en mogelijkheden op via een immutabele `BoardDescriptor` met Strong Types. Heeft een later board géén `TAS5805M` maar een simpele `MAX98357A` (alleen één `SD_MODE` mute-pin, nul I²C)? Dan wijst dat board-profiel naar een mini `amp_gpio_enable` implementatie en blijft al het andere identiek.

---

## 3. Strikte Geheugen-, Task- & Ownership-Architectuur op ESP32

Conform [AGENTS.md](../AGENTS.md) **Regel 1 t/m 7** en **Kritieke Systeeminvariant #3** verdelen we het geheugen en de FreeRTOS-taken op de `ESP32-WROVER-IE` als volgt:

### 3.1 Geheugenscheiding: Interne SRAM (`.dram0.bss`) vs. Gemapte PSRAM (`EXT_RAM_BSS_ATTR`)

| Geheugenblok | Omvang | Fysiek Segment | Attribuut | Reden (Invariant #3) |
|---|---|---|---|---|
| `EspAudioDmaRings_Owned` (`capture_ring` + `playback_ring` = `2 × 16 × 1920 B` + I²S conversiebuffer `960 × 8 B`) | **`~69,1 KB`** | **Interne SRAM** (`0x3FFB0000+`) | `DRAM_ATTR` (statisch) | Blijft **100% bereikbaar wanneer NVS-flash schrijft** en SPI-cache/PSRAM kort gepauzeerd wordt → **0 audio-haperingen en 0 cache-panics**! |
| I²S0 Hardware DMA Descriptors (`6 × 240` stereo 32-bit frames TX + RX) | **`~23,0 KB`** | **Interne DMA-SRAM** | Intern in `driver/i2s_std` | Hardwarevereiste van de ESP32 I²S DMA-controller; vangt `30 ms` jitter op. |
| FreeRTOS Task Stacks (`audio_io_task` `8 KB` + `uhura_core_task` `32 KB`, statisch via `xTaskCreateStaticPinnedToCore`) | **`40,0 KB`** | **Interne SRAM** | `StackType_t` in `.dram0.bss` | FreeRTOS vereist interne SRAM voor task-stacks bij SPI-flash schrijfacties; `32 KB` geeft ruime marge voor `libopus` fixed-point lokale variabelen (`0` heap `malloc`). |
| `EspAppArena_Owned` (`IntercomCore_Owned` `~295 KB` + `SwitchboardClient_Owned` + peer-endpoints) | **`~310 KB`** | **Externe PSRAM** (`0x3F800000+`) | `EXT_RAM_BSS_ATTR` | Past moeiteloos in de `4 MB` gemapte PSRAM zonder interne SRAM op te eten; behoudt volledige 4-spreker Opus-mixcapaciteit gelijk aan Linux/Win11! |

Bij elke boot verifieert **Stap B1** dit hard met `assert(esp_ptr_internal(&g_sram_audio))` en `assert(esp_ptr_external_ram(&g_psram_app))` vóór de applicatie start!

### 3.2 Exacte Strong Types & `_Owned` / `_Loaned` Interfaces (Regel 2, 3 & 7)

Geen enkele module in `include/platform/esp32/` gebruikt ruwe `int`s voor pinnen, I²C-adressen, spanningen of volumes:

```c
/* Strong Types voor ESP32 Hardware-Abstractie (Regel 3) */
typedef struct { int16_t pin; }      OptGpioPin;     /* -1 = niet aanwezig op dit board */
typedef struct { uint8_t pin; }      GpioPin;        /* Verplichte fysieke GPIO (0..39) */
typedef struct { uint8_t addr7; }    I2cAddr7;       /* 7-bit I2C adres (0x08..0x77) */
typedef struct { uint32_t hz; }      I2cClockHz;     /* Bijv. 100000U of 400000U */
typedef struct { uint32_t mv; }      Millivolts;     /* Gemeten voedingsspanning (PVDD) */
typedef struct { uint8_t percent; }  VolumePercent;  /* 0..100% gebruikersvolume */
typedef struct { int16_t half_db; }  AttenuationHalfDb; /* TAS5805M 0.5 dB stappen */

typedef enum {
    BOARD_ID_SONOCOTTA_LOUDER_ESP32_H9 = 1,
    BOARD_ID_UHURA_CUSTOM_PROTO        = 2
} BoardId;

typedef enum {
    MIC_SOURCE_SYNTH_TONE = 0, /* Synthetische 440 Hz spraak-vervanger (onbestukte mic-header) */
    MIC_SOURCE_I2S_LEFT   = 1, /* ICS-43434 / INMP441 op U7 (LR = GND) */
    MIC_SOURCE_I2S_RIGHT  = 2  /* ICS-43434 / INMP441 op U8 (LR = 3V3) */
} MicSourceMode;

/* Immutabele Board-beschrijving (geen verwisselbare velden — Regel 7) */
typedef struct {
    BoardId       id;
    const char   *name;
    GpioPin       i2s_bclk;
    GpioPin       i2s_ws;
    GpioPin       i2s_dout;
    OptGpioPin    i2s_din;
    OptGpioPin    i2s_mclk;
    OptGpioPin    i2c_sda;
    OptGpioPin    i2c_scl;
    I2cClockHz    i2c_clock;
    bool          i2c_enable_internal_pullups;
    OptGpioPin    amp_pdn_pin;
    OptGpioPin    amp_fault_pin;
    OptGpioPin    vdd_sense_adc_pin;
    OptGpioPin    onboard_ptt_pin;     /* GPIO0 (SW4) op Louder-ESP32 */
    OptGpioPin    eth_spi_cs_pin;      /* GPIO5 op Louder-ESP32 (hoog houden in rust) */
    OptGpioPin    eth_rst_pin;         /* GPIO14 op Louder-ESP32 */
} BoardDescriptor;

/* Centrale eigenaar van de gedeelde I2C-bus (Regel 2 & 4) */
typedef struct {
    void       *idf_master_bus_handle; /* Opaque i2c_master_bus_handle_t buiten header */
    I2cClockHz  clock;
    uint32_t    error_count;
    bool        is_initialized;
} I2cBus_Owned;

/* TAS5805M versterker-context (uitsluitend eigenaar van het amp-device) */
typedef struct {
    void         *idf_dev_handle;
    I2cAddr7      addr;
    GpioPin       pdn_pin;
    OptGpioPin    fault_pin;
    VolumePercent current_volume;
    VolumePercent max_safe_volume; /* Automatisch begrensd op ~25% bij VDD < 6000 mV (USB-C!) */
    bool          is_playing;
    bool          is_muted;
    bool          is_initialized;
} Tas5805mAmp_Owned;
```

### 3.3 Lock-Free Twee-Taken Model op Dual-Core Xtensa LX6 (`0` Gedeelde Mutexen!)

Precies zoals bewezen in Linux en Windows 11 gebruiken we **nul gedeelde mutexen** tussen audio en netwerk:

1. **Core 1 (`audio_io_task`, hoge prioriteit, interne SRAM):**
   - Leest en schrijft synchroon blokken van `960` stereo 32-bit frames (`20 ms` @ `48 kHz`) op `I2S0` DMA.
   - Converteert `24-bit-in-32-bit` mic-samples (of synthetische `440 Hz` testtoon bij `MIC_SOURCE_SYNTH_TONE`) naar `PcmFrame_Owned` en pusht lock-free in `capture_ring` (`SpscPcmRing_Owned` in SRAM).
   - Popt `PcmFrame_Owned` uit `playback_ring` (met dezelfde `2-frame` = `40 ms` prefill-drempel en drift-cap als Windows/Linux; bij leegstand stuurt hij exacte digitale `0`-samples zodat de `TAS5805M` I²S-klok **nooit** stilvalt!).
2. **Core 0 (`uhura_core_task`, deterministische `20 ms` `esp_timer` / `vTaskDelayUntil` cadans):**
   - Leest niet-blokkerend LwIP UDP sockets (`4710` `LAN_BEACON` + `4711` `'UHUR'` v2), pollt knoppen (`GPIO0` / `MCP23017` op `50 ms`), draait `IntercomCore_tick_frame` in PSRAM (met `MonotonicTimeUs` rechtstreeks uit `esp_timer_get_time()` — **Zero-Wall-Clock!**), en stuurt volume/nood-override en mute-transities via `I2cBus_Owned` naar de `TAS5805M`.

---

## 4. Het Stapsgewijze Bring-Up Plan (`Stap B1 t/m B4`)

We bouwen en flashen de **Louder-ESP32 H9** in **vier kleine, afzonderlijk verifieerbare stappen** (selecteerbaar via één Kconfig-keuze `CONFIG_UHURA_BRINGUP_STAGE` zodat eerdere bring-up zelftests bewaard blijven voor nieuwe boards!). We gaan pas naar de volgende stap nadat alle acceptatiecriteria (`A1..An`) van de huidige stap op jouw fysieke board geslaagd zijn.

---

### Stap B1 — Boot, Flash, PSRAM/SRAM-Bewijs, `VDD_ADC` & On-Chip Core Benchmark *(Voltooid & Bewezen op Hardware ✅ — 2026-12-04)*
- **Hardware nodig:** Alleen de kale **Louder-ESP32 H9** aan een **USB-C datakabel** (`COM8`, `CH340C`).
- **Gemeten & bewezen op fysiek exemplaar (`MAC e0:8c:fe:b8:10:f4`):**
  - **Chip & Geheugen:** `ESP32-D0WD-V3 (revision v3.1)`, **`8 MB` QIO SPI Flash @ `80 MHz`** + **`8 MB` Quad PSRAM @ `80 MHz`** (`4 MB` gemapt op `0x3F800000`).
  - **Drie gouden bring-up vangsten op dag 1 (vóór er één speaker aangesloten was!):**
    1. `DRAM_ATTR` op ESP32 plaatste nul-arrays in Flash-`.data` (`+98 KB` `.bin`); statische C-opslag zonder `DRAM_ATTR` landt schoon in `.dram0.bss` (`0x3ffbb510`, `423 KB` `.bin`).
    2. `libopus` met `VAR_ARRAYS=1` alloceerde `> 32 KB` aan C99 VLA's op de FreeRTOS-stack (`silk/NSQ_del_dec.c`); opgelost met een **zero-VLA, zero-`malloc` statische PSRAM-pseudostack (`NONTHREADSAFE_PSEUDOSTACK` + `CUSTOM_SUPPORT`)** → **`13,4 KB` vrije stackmarge**.
    3. Desktop Fullband (`Complexity 5`, `20 kHz` SILK+CELT, `DIO` `40 MHz`) kostte `33,4 ms` per `20 ms` frame; met **`ENCODER_PROFILE_MCU_SPEECH_FAST`** (`8 kHz` Wideband SILK HD-Speech, `Complexity 0`, `100%` LBRR FEC) + **`80 MHz` `QIO`** zakte dit naar:
       - **RX (`AEAD Unseal + Jitter + Opus Decode + DSP`):** gem. **`3.475 µs` (`17,3%` van 1 core)**, piek `7.282 µs`.
       - **TX (`DSP + Opus Encode + LBRR FEC + AEAD Seal`):** gem. **`11.955 µs` (`59,7%` van 1 core)**, piek `13.557 µs` (`129 B` UDP-pakket).
  - **Voeding & Lijnen:** `GPIO36` (`VDD_ADC`, eFuse gekalibreerd) mat **`4,95–4,97 V`** → automatisch herkend als **USB-C voeding (`Max Vol: 25%`)**; `AMP_FAULT#` (`GPIO34`) = **`1` (`HOOG` via `R10` `10 kΩ`)**; `203 KB` vrije DMA-SRAM en `3.381 KB` vrije PSRAM over!
- **Acceptatiecriteria Stap B1:**
  - [x] `A1.1`: Firmware bouwt zonder warnings (`-Wall -Wextra -Werror`) en flasht op `COM8` (`423 KB` image).
  - [x] `A1.2`: Bootlog bevestigt `8 MB` PSRAM, `esp_ptr_internal` (`0x3ffbb510`) voor audio-ringen, `esp_ptr_external_ram` (`0x3f800000`) voor `IntercomCore_Owned`, en `203 KB` vrije interne DMA-SRAM.
  - [x] `A1.3`: Volledige `20 ms` Opus + Monocypher cyclus draait op **`3,48 ms` RX (`17,3%`)** en **`11,96 ms` TX (`59,7%`)** — ruim binnen het `20.000 µs` budget op één enkele core!
  - [x] `A1.4`: `VDD_ADC` leest `4,95 V` (USB-C) en `SW4` (`GPIO0`) wordt elke `20 ms` live bewaakt.

---

### Stap B2 — Gedeelde I²C-Scan, Veilige `TAS5805M` Init & Pop-Vrije Testtoon / Chime
- **Hardware nodig:** Louder-ESP32 H9 aan USB-C (of 12 V na polariteitscontrole) + **passieve luidspreker(s)** op schroefklem `U10`/`U11`.
- **Wat we bouwen:**
  1. `i2c_bus_esp32.c`: veilige I²C-bus eigenaar op `SDA=21`, `SCL=27` (`100 kHz`) met niet-destructieve **I²C-adres-scanner (`0x08..0x77`)** bij opstarten (bevestigt exact welk adres `0x2C..0x2F` de `TAS5805M` op H9 gebruikt én toont direct of er al een `MCP23017` of `SSD1362` meeluistert).
  2. `audio_i2s_esp32.c` + `amp_tas5805m.c`: strikte `I2S0`-klok-vóór-`PDN#`-hoog sequentie (§1.2), automatische **USB-C volumebegrenzer** (`max 25%` / `-24 dB` zolang `VDD < 6,0 V`), uitlezen van `DIE_ID (0x67)` en live bewaking van `AMP_FAULT#` (`GPIO34`) + `GLOBAL_FAULT1/2`.
  3. **Interactief UART Bring-up Menu:**
     - `[c]` = Speel de 2-toons UHURA intercom-chime (`587 Hz → 880 Hz`) éénmalig af en keer terug naar stilte.
     - `[4]` = Speel `1,0 s` zuivere `440 Hz` sinus op begrensd volume.
     - `[+]` / `[-]` / `[m]` = Volume stap omhoog/omlaag / Mute-test.
     - `[f]` = Lees en toon alle `TAS5805M` status-, power-state- en fault-registers + `VDD_ADC` spanning.
- **Acceptatiecriteria Stap B2:**
  - `A2.1`: **Nul inschakel-knal of plop** bij koude start, reset (`SW3`) én tijdens flashen.
  - `A2.2`: I²C-scan vindt `TAS5805M`, `DIE_ID` klopt, `POWER_STATE` bereikt `Play` zonder `CHAN_FAULT` of `CLK_FAULT`.
  - `A2.3`: `[c]` speelt de UHURA-chime helder en onvervormd af en keert geruisloos terug naar stilte.
  - `A2.4`: Loskoppelen/simuleren van een I²C-fout veroorzaakt **géén rebootlus**, maar logt de fout en houdt de versterker veilig gemute.

---

#### Stap B2 — Opgesplitst in drie hardware-verifieerbare substappen
- **B2a — Klok, I²C-scan & registers uitlezen (speaker blijft stil):** `i2c_bus_esp32.c`, `audio_i2s_esp32.c` (`AudioI2s_Owned`, I2S0 TX+RX samen aangemaakt, APLL, `auto_clear`, `audio_io_task` op Core 1 met `8 KB` SRAM-stack), `amp_tas5805m.c` (alleen `PDN#` → `DEEP SLEEP` + uitlezen), `bringup_b2_esp32.c`. Pure registerlogica in `tas5805m_regs.h` (header-only, host-getest in `tests/test_tas5805m_regs.c`).
- **B2b — Play & `440 Hz`:** datasheet §7.5.3.1: Hi-Z (DSP aan) → ≥ 5 ms → ADR/FAULT#-pin als FAULTZ-uitgang → volume via `PowerSense`-plafond (`demping_halve_dB = (100 − pct) × 64 / 100`, `0 %` = `0xFF` mute) → `FAULT_CLEAR` → Play. **Géén `RESET_CTRL`**: dat staat niet in de opstartprocedure, de `PDN#`-puls is al een volledige reset, en `RST_MOD` wist ook het DSP-coëfficiënten-RAM. Toon via de pure `core/tone_synth.c` (256-punts Q15-sinus, lineaire 5 ms fade-in/out, host-getest).
- **B2c — Chime, UART-menu & fouttest:** de bestaande core-chime (`DuplexGate`, G5→C6) kreeg 5 ms fade-in/out (geldt ook voor Linux & Windows; `tests/test_duplex_chime.c`) en wordt via exact het B4-codepad afgespeeld; `console_uart_esp32.c` leest toetsen niet-blokkerend; `I2cDevice_inject_faults()` (alleen met Kconfig `UHURA_I2C_FAULT_INJECTION`, standaard aan in stap B2) bewijst A2.4; `flash_com.ps1` stuurt toetsen door en kan gescript testen met `-SendKeys`.
- **Stap wisselen:** `pixi run esp-stage-louder B2` (zet de Kconfig-keuze in de bestaande build-`sdkconfig`; `sdkconfig.defaults` overschrijft een bestaande sdkconfig niet).

#### Stap B2a — Resultaten op hardware (2026-12-05)
| Check | Gemeten op Louder-ESP32 H9 (`COM8`) |
|---|---|
| Voeding | `4.970 mV` → USB-C |
| I²S0 klok + DMA | Na 200 ms: TX 10 / RX 9 blokken, 0 I/O-fouten; live stabiel (`TX=RX`, `err=0`) |
| I²C-scan na `PDN#` hoog | Eén apparaat: **`0x2D`** (= board-profiel) |
| `DIE_ID (0x67)` | **`0x00`** (niet `0x95`, dat is de `TAS5825M`; `TAS5806MD`-datablad: reset `0h`) |
| Reset-defaults | `DEVICE_CTRL_2 = 0x10`, `SAP_CTRL1 = 0x02` (I²S, 24-bit), `DIG_VOL_CTL = 0x30` (0 dB) |
| `POWER_STATE (0x68)` | `0x00` = `DEEP SLEEP` |
| `BCK_MON (0x38)` | `0x40` = 64 → de chip ziet de `64×fs` BCLK |
| Faults | `CHAN_FAULT`, `GLOBAL_FAULT1/2`, `OT_WARNING` = `0x00`; `AMP_FAULT#` hoog |
| **`PDN#`-bewijs** | Marker `0x31` in `DIG_VOL` → `PDN#` 15 ms laag (chip **NACKt** dan) → hoog → `0x30`: `GPIO33` reset/schakelt de chip echt uit (basis voor A2.4) |
| **Hoorbaar (A2.1, deel 1)** | Speaker op `U10`/`U11`: **geen plop of ruis** bij flashen, opstarten en `PDN#` hoog (bevestigd door gebruiker) |

**Open observatie:** bij de eerste scan na boot (`PDN#` al ~800 ms laag via `BoardSafeBoot` + `R9`) ACKt `0x2D` tóch, terwijl de chip 15 ms na een `PDN#`-puls níet ACKt. Niet veiligheidskritisch (de registerreset is bewezen), wel nog onverklaard; een meting van ACK vs. tijd na `PDN#` laag kan dit ophelderen.

#### Stap B2b — Resultaten op hardware (2026-12-05)
| Check | Gemeten op Louder-ESP32 H9 (`COM8`, USB-C `4.960 mV`) |
|---|---|
| `POWER_STATE (0x68)` | `0x03` = **PLAY** (`DEVICE_CTRL_2 = 0x03`) |
| Volume | `DIG_VOL_CTL = 0x60` = −24,0 dB (USB-C-plafond 25 %) |
| Klokdetectie | `FS_MON = 0x09` (**48 kHz**), `BCK_MON = 0x40` (**64 × fs**), `CLKDET_STATUS = 0x08` |
| Faults | `CHAN_FAULT`, `GLOBAL_FAULT1/2`, `OT_WARNING` = `0x00`; `AMP_FAULT#` (nu echte FAULTZ-uitgang) hoog |
| `440 Hz`, 1,0 s, −6 dBFS | 50 frames gemaakt, **50 audioblokken** naar I²S, **1** audio→stilte-overgang (= geen onderbreking), 0 I/O-fouten |
| Live (5 s-interval) | `PLAY`, `TX = RX`, `err = 0`, VDD `4.930–4.970 mV` tijdens toon |

**Bring-up les:** een `assert` in de bring-up-taak (frame geleend vóór `PcmFrame_init_silence`) gaf een reboot-lus; elke herstart doorliep weer PDN# → Play. Het `_Owned`/`_Loaned`-contract (`PcmFrame_loan_mut` eist `is_valid`) ving de fout direct.

**Hoorbaar (A2.1/A2.3, bevestigd door gebruiker):** geen plop bij Play, zuivere `440 Hz`-toon, geen tik bij begin of einde.

#### Stap B2c — Resultaten op hardware (2026-12-05)
Gescript getest met `flash_com.ps1 -SendKeys "c4c4-4+m4mfx4r4c"` op `COM8`:

| Toets | Resultaat |
|---|---|
| `[c]` chime | 7/7 frames → 7 audioblokken, 1 audio→stilte-overgang (geen onderbreking) |
| `[4]` 440 Hz | 50/50 → 50 audioblokken, 1 overgang, 0 I/O-fouten |
| `[-]` / `[+]` | 20 % = `0x63` (−25,5 dB); `+` stopt op het plafond 25 % = `0x60` (−24 dB) |
| `[m]` | `DEVICE_CTRL_2 = 0x0B` (mute, chip-ramp) en terug `0x03`; toon tijdens mute loopt door, onhoorbaar |
| `[f]` | PLAY, 48 kHz / 64 fs, 0 faults, 0 NACKs, `AUTOMUTE_STATE = 0x03` in stilte |
| `[x]` (A2.4) | 1e geïnjecteerde fout breekt de bewakingsread → Hi-Z (2e fout) → `PDN#` laag; **firmware draait door, geen reboot** |
| `[r]` | `PDN#` hoog → `DIE_ID` → Hi-Z → volume → PLAY, daarna weer schone toon en chime |

**Meetles:** de eerste versie telde audioblokken als `TX − stilte` en kwam soms één tekort (49/50). Oorzaak: de stilte-teller loopt vóór de blokkerende DMA-write op, de TX-teller erna. Nu telt `tx_audio_blocks` op hetzelfde moment als de stilte-teller (bij het uitlezen van de ring), en klopt de telling exact.

**Bevestigd door gebruiker (A2.1/A2.3):** chime zonder tik, `[+]`/`[-]`/`[m]` zonder plop, en `SW4` speelt de chime. Daarmee is **Stap B2 volledig afgerond**.

### Stap B3 — Audio-Capture (`I2S_DAT_IN` óf Synthetische TX-Toon) & Knoppen (`SW4` / `MCP23017`)
- **Hardware nodig:** Zelfde opstelling als Stap B2; werkt **zowel zónder microfoonmodule** (via synthetische TX-modus + `SW4` knop) als **mét** een ingeprikte `ICS-43434`/`INMP441` module op `U7`/`U8` en/of `MCP23017` op I²C!
- **Wat we bouwen:**
  1. Volledige `I2S0` RX-keten op `GPIO13` (`24-bit` MSB-aligned in `32-bit` slot → `16-bit` mono PCM met DC-blocker / `150 Hz` high-pass uit `AudioDsp`) + keuze tussen `MIC_SOURCE_SYNTH_TONE`, `MIC_SOURCE_I2S_LEFT` en `MIC_SOURCE_I2S_RIGHT`.
  2. Lokale **2-seconden "Opnemen & Terugluisteren" loopback-proef** in het UART-menu (houd `SW4` of `MCP23017` Spreek-knop ingedrukt → neemt max. 2s op in PSRAM-testbuffer → speelt het na loslaten direct terug over de speakers + toont een live ASCII VU-meter op UART).
  3. Optionele `MCP23017` poller (`50 ms` op dezelfde `I2cBus_Owned`) als er een `0x20..0x27` expander op de bus gevonden wordt.
- **Acceptatiecriteria Stap B3:**
  - `A3.1`: Zonder microfoonmodule genereert indrukken van `SW4` (`GPIO0`) een schone synthetische testtoon door `AudioDsp` + `OpusEncoder` heen, zonder enige I²S-klokonderbreking naar de `TAS5805M`.
  - `A3.2` *(zodra microfoon aanwezig)*: Lokale 2s opname-en-terugspeeltest klinkt helder, zonder brom/clipping, en stopt 100% met opnemen zodra de knop losgelaten wordt.

---

#### Stap B3 — Uitgevoerd ontwerp (goedgekeurd 2026-12-05)
- **Audiotaak** (`audio_i2s_esp32.c`):
  - meet per RX-blok beide slots;
  - zet bij open capture-poort de gekozen bron om naar PCM16 met de board-pre-gain (`mic_pre_gain`, Louder H9: +24 dB, verzadigend) en pusht naar `capture_ring` (SRAM). Is de ring vol, dan gaat het blok weg en telt de overrun-teller op; de taak wacht nooit;
  - de synthetische bron (440 Hz, −20 dBFS, `ToneSynth`) wordt in dezelfde taak gemaakt, zodat het hele capturepad identiek wordt doorlopen.
- **GPIO13 interne pull-down** (ICS-43434-datasheet: SD heeft een pull-down nodig): een lege header leest exact 0. Zo is de microfoondetectie deterministisch.
- **Pure, host-geteste modules:**
  - `i2s_pcm_convert.h`: slot naar PCM16, pre-gain, verzadiging, slot-activiteit;
  - `core/pcm_meter.c`: piek/RMS in dBFS zonder libm, ASCII-balk;
  - `core/loopback_recorder.c`: begrensde opnemen-en-afspelen-state machine, max 2,0 s, stopt bij loslaten.
- **PSRAM-arena** `EspPsramCaptureArena_Owned` (opname plus Opus-encoder en -decoder, ~300 KB): mag in PSRAM, omdat alleen de bring-up-taak hem gebruikt, geen ISR of DMA.
- **Stap B3** draait de volledige B2-zelftest zonder opstarttoon, daarna de microfoontest en het menu:
  - SW4 = opnemen zolang ingedrukt;
  - `[l]` 2 s opnemen en afspelen;
  - `[o]` idem via Opus (36 kbps + FEC, MCU-spraakprofiel = B4);
  - `[s]` bron wisselen; `[v]` VU-meter.
- **Bewust geen live monitor** (microfoon direct naar speaker), want dat geeft rondzingen.
- **`MCP23017`-poller uitgesteld** tot de expander met knoppen is gesoldeerd. De datasheet staat in `docs/datasheets/`.

#### Stap B3 — Resultaten op hardware (2026-12-05)
| Check | Gemeten op Louder-ESP32 H9 (`COM8`) |
|---|---|
| A3.0 detectie | **U7 links: MICROFOON** (25/25 blokken), **U8 rechts: MICROFOON** (25/25); ruisvloer ~−75 dBFS @ 0 dB gain. Bron automatisch U7. |
| A3.0 capture-gezondheid | 100/100 en 250/250 blokken, **0 overruns**, 0 I/O-fouten, TX = RX (±1 blok in transit) |
| Omgevingsgeluid (na HPF+AGC) | rms −58..−65 dBFS, piek −46..−55 dBFS |
| `[l]` U7 en U8 | 2,00 s (plafond), afspelen 100/100 frames, 1 audio→stilte-overgang, 0 fouten → PASS |
| `[o]` Opus, U7 | Encode gem. **7,4 ms** / piek 8,4 ms, decode gem. **2,7 ms** / piek 3,0 ms, **85 B** gem. / 98 B max, 0 fouten → PASS |
| A3.1 synthetisch via Opus | 440 Hz −20 dBFS (AGC tilt naar −12 dBFS), encode gem. 8,9 ms / piek 11,7 ms, 90 B gem., afspelen 100/100 → PASS |

**Bevestigd door gebruiker (A3.2):** spraak via SW4 (ingedrukt houden) en via `[o]` (Opus, B4-profiel) klinkt helder, en de opname stopt bij loslaten. Daarmee is **Stap B3 afgerond** (MCP23017-poller volgt na het solderen).

### Stap B4 — Volledige UHURA Intercom App: NVS-Identiteit, Wi-Fi, Off-Grid `LAN_BEACON` & Switchboard
- **Hardware nodig:** Louder-ESP32 H9 met luidsprekers op Wi-Fi, samen met jouw **Windows 11 (`uhura.exe`)** en/of **Linux (`uhura`)** post!
- **Wat we bouwen:**
  1. `identity_nvs_esp32.c`: Eenmalige generatie en opslag van `NodeKeypair_Owned` in ESP32 NVS (`esp_fill_random()`) → print `"Mijn Code: XXXX-XXXX-XXXX-XXXX"` bij boot op UART. **Inclusief een gemeten NVS-schrijftest tijdens lopende audio (B4c).** Die laat zien hoe lang de onderbreking duurt. Een flash-write zet alle taken stil, ook als de audio in SRAM staat; zie vondst 1 hieronder. Daarom geldt: nooit schrijven tijdens audio.
  2. `net_lwip_esp32.c`: Snelle Wi-Fi STA connectie + niet-blokkerende LwIP UDP-sockets voor:
     - **Poort `4710`:** Off-Grid `108 B` `LAN_BEACON` (Subnet-Broadcast + Multicast `239.255.85.72:4710` met `IGMP` lidmaatschap én Unicast-Echo reply `< 100 ms`).
     - **Poort `4711`:** Versleutelde `'UHUR'` v2 spraak/heartbeats + optionele **Switchboard uplink** (`l18l.nl:4711`) voor bereikbaarheid over 4G/internet!
  3. Volledige `main_esp32.c` integratie met Push-to-Talk (`SW4` / `MCP23017` / UART toetsen), **100% Nood-Volume Override** (begrensd op wat de gemeten `VDD_ADC` voeding veilig toelaat!) en geautoriseerd **30,0s Welzijns-Luistervenster** (`allow_listen` in NVS/config).
- **Acceptatiecriteria Stap B4 (Einddoel Fase 2b):**
  - `A4.1`: Binnen `~2 seconden` na spanning erop verschijnt het ESP32-board automatisch als groene post (bijv. `#3 LouderESP`) in **Windows 11 (`uhura.exe`)** én op **Linux (`uhura`)** — zelfs zónder internet (puur op LAN).
  - `A4.2`: Ingesproken spraak vanaf Windows 11 of Linux klinkt direct, helder en zonder haperingen uit de luidsprekers van de Louder-ESP32 (`80 ms` zelfherstellende jitterbuffer).
  - `A4.3`: Indrukken van `SW4` (`GPIO0`) op de Louder-ESP32 stuurt versleutelde `'UHUR'` v2 audio terug naar Windows 11 & Linux.
  - `A4.4`: Een Welzijnsoproep vanaf een geautoriseerde post speelt de voor-toon op noodvolume en sluit na exact `30,0 s` (`1500` frames) of directe afbreek-actie gegarandeerd de microfoon.

#### Stap B4 — Uitgewerkt ontwerp (goedgekeurd 2026-12-05)

**Gebruikssituatie die het ontwerp stuurt:** intercoms **verhuizen regelmatig** naar mensen die er tijdelijk een nodig hebben. Denk aan iemand die na een knieoperatie slecht ter been is en de intercom op het nachtkastje heeft, zodat een naaste snel kan vragen of alles goed gaat, zonder telefoon. Bij elke verhuizing moet het kastje **volledig schoon** zijn: geen oude sleutels, kringen, Wi-Fi-gegevens of luisterrechten van de vorige bewoner.

**Vondsten (bronnen: ESP-IDF v6.1 docs, `spi_flash_concurrency.rst`, `random.rst`, `nvs_flash.h`):**
1. **Flash schrijven of wissen zet op de ESP32 alle taken stil** (beide cores, PSRAM onbereikbaar). Alleen IRAM-ISR's draaien door. Het wissen van een sector duurt 45–300 ms, en de I²S-DMA overbrugt maar 30 ms. Daarom geldt: **NVS-writes alleen als het toestel stil is**, nooit tijdens een gesprek. Invariant #3 is hierop aangepast.
2. De I²S-ISR draait nu niet vanuit IRAM. Tijdens een flash-operatie herhaalt de DMA dan de laatste 30 ms (gezoem). Daarom `CONFIG_I2S_ISR_IRAM_SAFE=y`: een onderbreking wordt stilte in plaats van zoem.
3. **Echte willekeur:** de RNG geeft alleen ware willekeur met de radio aan, of met `bootloader_random_enable()`. Dat laatste mag op de ESP32 **niet samen met ADC of I²S** draaien. Nieuwe sleutels worden daarom gemaakt **als allereerste stap van `app_main`**, vóór `PowerSense` (ADC), I²S en Wi-Fi, en daarna gaat `bootloader_random_disable()` aan. Dat werkt ook direct na een fabrieksreset, als er nog geen Wi-Fi is.
4. **`nvs_erase_all()` markeert sleutels alleen als gewist**; de bytes blijven in flash staan tot de garbage collector ze opruimt. Alleen **`nvs_flash_erase_partition("nvs")`** wist de flash-sectoren fysiek (`0xFF`).
5. ESP-IDF bewaart Wi-Fi-gegevens standaard ook in een **eigen** NVS-namespace (`CONFIG_ESP_WIFI_NVS_ENABLED=y`). Die zetten we uit, zodat de gegevens alleen in onze `uhura`-namespace staan. De partitie-wipe dekt het hoe dan ook af.
6. Er is **geen coredump-partitie** (`COREDUMP_ENABLE_TO_NONE`). Zo blijft dat: een coredump naar flash zou RAM met sleutels op flash zetten.
7. Wi-Fi standaard in powersave levert 100–300 ms vertraging op (DTIM), dus `WIFI_PS_NONE`. Wi-Fi en lwIP draaien op Core 0, dus `uhura_core_task` gaat naar **Core 1** (naast de audiotaak), in het tempo van de I²S-microfoonblokken. Afspelen krijgt 2 frames voorbuffer en drift-trim, net als `audio_alsa.c`.
8. Statisch DRAM is 140/180 KB, dus `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y` en de vrije heap meten.
9. Noodvolume "100 %" wordt op USB-C begrensd op 25 % (−24 dB). Dat is fysiek; voor echt gebruik is een 12 V-adapter nodig.

**Keuzes:**
- Wi-Fi-gegevens via het UART-menu in NVS (nooit in `sdkconfig` of git).
- Pure discovery-module in `core/`, eerst voor de ESP32; Linux en Windows later als aparte taak.
- Switchboard-uplink pas na B4.
- Invariant #3 aangepast, en nieuwe invariant #7 (volledige fabrieksreset).

**B4a — Identiteit, instellingen, fabrieksreset & Wi-Fi**
- `identity_nvs_esp32.c`: namespace `uhura` met:
  - de sleutel-seed;
  - de postnaam;
  - de kringen (standaard `thuis`);
  - Wi-Fi SSID en wachtwoord;
  - de allow-listen-lijst;
  - een schema-versie.

  `load_or_create` draait als eerste stap van `app_main` (vondst 3). De UART toont `Mijn Code: XXXX-XXXX-XXXX-XXXX`.
- UART-instellingen (lokaal, nooit via het netwerk):
  - `[w]` Wi-Fi (het wachtwoord wordt niet getoond);
  - `[n]` naam;
  - `[k]` kring;
  - `[a]` allow-listen;
  - `[i]` identiteit en instellingen tonen.

  Opslaan wordt **geweigerd zolang er audio of een gesprek loopt** (vondst 1).
- **Fabrieksreset `[F]`:**
  1. Vraag **pincode** (Kconfig `UHURA_FACTORY_RESET_PIN`, standaard `1234`) plus Enter, binnen 30 s. Een verkeerde of verlopen pincode doet niets.
  2. Nog één bevestiging: `Alle sleutels en instellingen wissen? [j/N]`.
  3. Netwerk stoppen (geen bakens meer), versterker veilig uit (Hi-Z, 6 ms, PDN# laag), zodat het wissen geen geluid geeft.
  4. **Geheimen in RAM wissen** met `NodeKeypair_wipe`, `KringKeyring_wipe`, `IntercomCore_wipe` (sessiesleutels) en `SwitchboardClient_wipe`. RAM en PSRAM blijven bij een soft reset bewaard, dus dit is nodig.
  5. **`nvs_flash_erase_partition("nvs")`**: alle sectoren fysiek gewist (vondst 4).
  6. **Verifiëren:** NVS opnieuw initialiseren en controleren dat de namespace `uhura` en de seed `NOT_FOUND` geven. Een mislukte verificatie wordt groot gemeld en niet verzwegen.
  7. `esp_restart()`. Bij het opstarten wordt meteen een **nieuwe identiteit** gemaakt, met een nieuwe code, en vraagt het kastje om Wi-Fi.

  De pincode is een **beveiliging tegen ongelukken, geen beveiliging tegen kwaadwillenden**: wie USB-toegang heeft, kan ook herflashen. Later komt hetzelfde via de Wi-Fi-portal en/of een knoppencombinatie op de MCP23017. Die roepen dan dezelfde `FactoryReset_execute()` aan.
- `net_wifi_esp32.c`: verbinden als station, `WIFI_PS_NONE`, automatisch opnieuw verbinden met oplopende wachttijd, en IP, RSSI en vrije heap tonen.
- **Acceptatie B4a:**
  - **A4.0:** na een herstart dezelfde code; Wi-Fi verbonden met een IP-adres; audiotellers ongestoord.
  - **A4.W:**
    - na `[F]` met pincode is er een **andere** code;
    - de NVS-statistiek toont 0 gebruikte entries in `uhura`;
    - er zijn geen Wi-Fi-gegevens meer;
    - een verkeerde pincode doet niets;
    - de wipe geeft geen geluid.

**B4b — Ontdekking & live spraak met Windows/Linux**
- Pure discovery-module in `core/` met host-tests.
- `net_lwip_esp32.c`: poort 4711 (unicast, niet-blokkerend) en poort 4710 (broadcast plus multicast met IGMP), elke 5 s een baken.
- `uhura_core_task` op Core 1, per microfoonblok:
  1. ontvangen pakketten verwerken;
  2. `IntercomCore_tick_frame`;
  3. het speakerframe naar de afspeelbuffer;
  4. uitgaande pakketten versturen.

  Het versterkervolume volgt `IntercomCore_effective_volume`, begrensd door de voeding.
- SW4 is de spreekknop: iedereen tegelijk (All-Call). `[1]`–`[9]` kiest één post. Er komen meters bij voor CPU per frame, jitter en FEC/PLC.
- **Acceptatie:**
  - **A4.1:** zichtbaar op Windows en Linux binnen 2 s **nadat Wi-Fi verbonden is**;
  - **A4.2:** spraak van Windows/Linux naar de ESP32 klinkt helder;
  - **A4.3:** SW4 stuurt versleutelde spraak naar Windows en Linux.

#### Stap B4b — Uitvoering & resultaten (2026-12-05)
**Gebouwd:**
- **`core/discovery_engine.c`** (puur, `tests/test_discovery_engine.c`):
  - eigen baken bouwen per kring;
  - een ontvangen baken openen met de keyring;
  - eigen reflectie negeren;
  - de peer toevoegen aan `IntercomCore`, met het audio-endpoint = IP van de afzender + de audiopoort uit het baken;
  - een loop-vrije `UNICAST_REPLY`-echo maken.

  Getest:
  - A↔B koppelen in één echo;
  - geen antwoord op een antwoord;
  - een vreemde kring wordt genegeerd;
  - geknoeide of te korte pakketten worden afgewezen.

  De naam is `DiscoveryEngine_*`, omdat `LanDiscovery_*` al in de Linux- en Windows-adapters bestaat; die hebben nog een eigen kopie van deze logica.
- **`net_udp_esp32.c`:**
  - poort 4711: unicast spraak naar elk endpoint (invariant #4);
  - poort 4710: subnet-broadcast (`ip | ~netmask`) plus multicast `239.255.85.72` (IGMP-join na elke (her)verbinding, TTL 1, geen loopback), en de unicast-echo;
  - niet-blokkerend, met begrensde lussen.
- **`bringup_b4_intercom.c`:** de intercom-modus.
  - Hij start automatisch als Wi-Fi is ingesteld; `[t]` stopt, `[T]` start opnieuw.
  - Per I²S-microfoonblok (20 ms, dezelfde klok als de speaker):
    1. multicast-join;
    2. discovery ontvangen (max 8);
    3. audio ontvangen (max 32);
    4. SW4 = spreekknop;
    5. `IntercomCore_tick_frame`;
    6. speakerframe naar de afspeelbuffer (2 frames voorbuffer, nooit meer dan 120 ms latentie);
    7. versturen;
    8. elke 5 s bakens.
  - De taak draait in B4 op **Core 1**; Wi-Fi en lwIP draaien op Core 0.
  - **Volume:** `IntercomCore` schaalt digitaal (ook het noodvolume, net als Linux/Windows); de TAS5805M staat vast op het voedingsplafond. Op USB-C kan het dus nooit harder dan −24 dB.
  - **All-Call is een stand van de adapter.** `IntercomCore_set_targets` filtert op al bekende posten; daarom wordt "iedereen" bij **elke** druk op de spreekknop opnieuw gekozen (vondst: zonder dat bleef het doel "niemand" zolang er nog geen post bekend was).
  - Toetsen: `[0]` iedereen, `[1]`–`[9]` één post aan/uit, `[p]` posten, `[+]`/`[-]` volume, `[i]` info, `[F]` reset.
  - Elke 5 s een statusregel: Wi-Fi, posten online, audio rx/tx, bakens, CPU per frame, overruns, heap.

**Gemeten zonder tegenpost** (Wi-Fi kwam zonder antenne niet tot stand):
- intercom-modus stabiel, **CPU gemiddeld 0,59 ms, piek 0,81 ms per frame** (geen spraak, geen posten);
- 0 microfoon-overruns, 0 stalls;
- interne heap 63 KB;
- `[t]`/`[T]` stoppen en starten zonder reboot.

**Tegenpost-test met antenne (2026-12-05):**
- **A4.1:** de ESP32 vindt `LaptopEdwin` (Windows, 192.168.2.12) en `KP300` (192.168.2.100) binnen seconden na verbinden. De gebruiker bevestigt dat `LouderESP32` op Windows en Linux in beeld komt.
- **A4.3 (SW4 → Windows/Linux):** 1.740 versleutelde pakketten, 0 fouten, hoorbaar.
  - CPU tijdens zenden naar 2 posten: gemiddeld 6–12 ms, piek **15,7 ms** per 20 ms-frame.
  - 0 overruns; de audio-DMA liep gelijk op (TX = RX).
- **Eenmalige CPU-piek** van 44–54 ms bij het vinden van een nieuwe post (X25519-sessiesleutel). De microfoonbuffer vangt dat op.
- **Vondst: unicast-ontvangst liep vast door A-MPDU.** Het aantal ontvangen pakketten op poort 4711 bleef 300 s lang op **15** staan. Gerichte spraak en heartbeats van de posten kwamen dus niet binnen, terwijl broadcast-bakens wel bleven aankomen en zenden gewoon werkte.
  - Verklaring: een vastgelopen herordenbuffer van een A-MPDU Block-Ack-sessie (`<ba-add> tid:6/tid:0` direct na verbinden), bij −90 dBm op een hotspot-achtig AP (lokaal beheerde BSSID).
  - Oplossing: **`CONFIG_ESP_WIFI_AMPDU_RX_ENABLED=n`**. Spraakpakketten zijn ongeveer 130 B, dus aggregatie levert niets op.
  - Resultaat: **2.560 pakketten in 70 s (ongeveer 50 per seconde)**, speaker-piek tot −26 dBFS, de ESP32 "hoort #2".
  - De statusregel toont nu ook "rx deze 5 s", "speaker-piek" en "hoort", zodat "hoorbaar" objectief te meten is.
- **Les:** het gehoor van de tester alleen was niet genoeg. Er stond een tweede ontvanger (`KP300`) in de buurt. Daarom meten we nu wat de ESP32-speaker werkelijk afspeelt.

**Nog te bevestigen:** een gecontroleerde spraaktest Windows → ESP32 met de nieuwe meters, en de kwaliteit bij −90 dBm.

**Nog te testen (A4.1–A4.3), vraagt eerst de externe antenne:**
- `uhura.exe` op Windows (zelfde Wi-Fi, kring `thuis`) moet de ESP32 binnen 2 s na verbinden als post tonen;
- spraak Windows → ESP32 helder;
- SW4 → Windows.
- Daarbij CPU per frame tijdens spraak meten (verwacht ≤ 12 ms, zie B1/B3).

#### Gebruikerswens microfoongevoeligheid (2026-12-05)
- **Wens:** de ESP32-microfoon moet **zo gevoelig mogelijk** zijn. Als er bij de bewoner (bijv. ma) echt iets mis is, moet de naaste alles kunnen horen, ook zacht of op afstand.
- **Rondzingen in de test was correct gedrag:** de laptopspeaker stond naast de intercom. In een echte kamer staan de posten niet naast elkaar, en tijdens het 30 s-luistervenster staat de ESP32-speaker 100 % uit (DuplexGate), dus kan hij zelf niet rondzingen.
- **De huidige versterkingsketen op de ESP32 (Louder H9 + ICS-43434):**

  | Stap | Versterking | Effect |
  |---|---|---|
  | ICS-43434 | −26 dBFS bij 94 dB SPL | ruisvloer ~−75 dBFS (gemeten in B3) |
  | Digitale pre-gain (`mic_pre_gain`) | **+24 dB** | 0 dBFS ≈ 96 dB SPL; spraak op 30 cm ≈ −26 dBFS |
  | AGC normaal (PTT) | tot +9,5 dB | |
  | AGC Care/far-field (luistervenster) | tot **+24 dB** bij geluid, maar **max +6 dB** als de framepiek onder `AGC_FAR_NOISE_FLOOR_PEAK = 90` (≈ −51 dBFS) blijft | |

- **Aandachtspunt voor B4c:** na de +24 dB pre-gain ligt de ruisvloer van de ESP32 rond **−51 dBFS**. Dat is precies de drempel waarop de far-field-AGC "stille kamer" (+6 dB) en "geluid" (+24 dB) onderscheidt. Die drempels zijn afgesteld op pc-microfoons. Op de ESP32 kan de AGC daardoor gaan pompen, of juist zacht geroep als stilte behandelen.
- **B4c meet daarom** in het luistervenster:
  - de ruisvloer;
  - zacht roepen op 3–6 m afstand;
  - kloppen op een deur.

  Daarna kiezen we, met de meetwaarden erbij:
  - de drempel per board/platform instelbaar maken; of
  - de pre-gain aanpassen.

  Gevoeligheid gaat daarbij vóór ruisonderdrukking.

#### Stap B4c — Resultaten op hardware (2026-12-05)
**Robuustheid (door Claude getest):**

| Test | Resultaat |
|---|---|
| `[N]` 20× NVS-write tijdens audio | samen 34 ms, langste write 2,2 ms → **+3 stilteblokken (60 ms gat in de speaker)**, 1 speakerframe weg, 0 microfoon-overruns, 0 I/O-fouten. Zonder sector-erase; met erase (45–300 ms) wordt het erger. Bevestigt invariant #3: nooit schrijven tijdens audio. |
| `[R]` Wi-Fi bewust verbroken (bij −90 dBm) | weer verbonden na **10,7 s**, multicast opnieuw aangemeld, beide posten terug zonder ingreep. Traag door mislukte pogingen op −90 dBm. |

**Welzijnsoproep (A4.4), LaptopEdwin met luisterrecht, RSSI nu −61..−65 dBm (antenne goed), 0 verzendfouten:**
- `*** MIC AAN ***` met de naam en code van de beller. Volume **100 %** tijdens de oproep, daarna terug naar 80 %.
- Audio gaat exclusief naar `#2`. De gebruiker hoorde het **kloppen**.
- **Venstersluiting:**
  - na 18,05 s, doordat de beller opnieuw sprak (ontwerp: dan gaat de microfoon dicht zodat de bewoner hem hoort, zie `intercom_core.c`);
  - na 28,40 s en 5,08 s, met **SW4**: afgebroken, en het antwoord ging **alleen naar `#2`**.
  - **vanzelf afgelopen na 30,10 s** (beller stil, geen SW4). Daarna `volume 80% | luisteren`.
    - Verwacht: 6 frames voortoon (120 ms, microfoon nog dicht) + 1500 frames microfoon open = 30,12 s in de toestand `AUTO_REPLY_TX`.
    - Gemeten 30,10 s; het verschil zit binnen één frame (20 ms) van de meetkorrel. De microfoon stond dus precies **30,0 s** open. Ook bewezen in `tests/test_care_listen.c` (1500 ticks).
    - Tijdens dat venster: CPU-piek 18,9 ms, 0 overruns, 0 verzendfouten, RSSI −63 dBm.
- **Vondst en fix (`fd184d3`): All-Call na een antwoord.**
  - Fout: na een antwoord met SW4 tijdens het venster bleef het doel op de beller staan, ook voor de volgende gewone drukken.
  - Fix: bij het loslaten van dat antwoord gaat het doel terug naar ALLEN.
  - Op de hardware bevestigd:
    ```
    SW4: luistervenster afgebroken, antwoord gaat ALLEEN naar #2
    >>> SPREKEN -> doel: #2
    antwoord klaar: doel terug naar ALLEN (All-Call)
    >>> SPREKEN -> doel: ALLEN (All-Call)
    ```
  - Beide posten hoorden de volgende druk. Signaal −60 dBm, 0 verzendfouten, 0 overruns.
- **Far-field-AGC in het venster:** steeds **×14–×16 (+23–24 dB)**, ook in stilte.
  - De ruisvloer vóór de AGC is rms −58..−59 dBFS, met een piek rond **−42 dBFS**. Dat ligt boven de stiltedrempel van −51 dBFS, dus de stilte-begrenzing (+6 dB) grijpt op de ESP32 **nooit** in.
  - Gevolg: **altijd maximale gevoeligheid** (wens van de gebruiker), ten koste van hoorbare ruis bij de luisteraar (rms ongeveer −35 dBFS).
  - **Besluit:** zo laten, want gevoeligheid gaat voor. Een instelbare drempel per board is een optie voor later, als de ruis stoort.
- **CPU in het venster:** gemiddeld 10–12 ms, **piek 25,5 ms** per 20 ms-frame (far-field encode met `OPUS_SIGNAL_AUTO`). De microfoonbuffer (16 frames) vangt dat op, met 0 overruns. Wordt ingehaald zolang het gemiddelde onder de 20 ms blijft.
- **Bug gevonden en opgelost:** na het antwoord via SW4 gingen ook de volgende gewone SW4-drukken alleen naar de beller. Nu gaat het doel bij het loslaten terug naar ALLEN.

**B4c — Care-Listen & robuustheid**
- De allow-listen-lijst staat alleen lokaal (invariant #5).
- Care-Listen van 30,0 s, met voortoon en noodvolume (begrensd door de voeding). Dat is **A4.4**.
- Een **gemeten** NVS-write tijdens een gesprek, om vondst 1 vast te leggen.
- Wi-Fi verbreken en opnieuw verbinden tijdens een gesprek.

**Aandachtspunt bij verhuizen:** na een wipe heeft het kastje een nieuwe code. Oude posten (Windows/Linux) die de vorige code in hun allow-listen-lijst hadden, moeten die regel weghalen. Het nieuwe kastje kunnen ze niet meer ongevraagd afluisteren, want het heeft andere sleutels.

#### Stap B4a — Resultaten op hardware (2026-12-05)
| Check | Gemeten op Louder-ESP32 H9 (`COM8`) |
|---|---|
| Eerste boot | `[B4] Identiteit: OK (NIEUW aangemaakt)`, code `8196-DE0E-DC04-D5FB`, standaardnaam `Uhura-8196`, kring `thuis`, 0 luisterrechten, NVS 10 entries in 1 namespace |
| Instellingen (`-SendKeys`) | `[n]` naam `TestKastje` en `[k]` kring `proefkring` opgeslagen (`Opslaan in NVS: OK`); `[a] +ABCD` geweigerd als ongeldige code |
| **A4.0** persistentie | Na een hardware-reset: zelfde code, naam en kring |
| Wi-Fi-driver | `wifi:config NVS flash: disabled` (gegevens alleen in `uhura`), `WiFi/LWIP prefer SPIRAM` |
| Heap | Intern vrij **137 KB vóór** Wi-Fi-init en **64 KB erna** (grootste blok 62 KB); PSRAM ~3 MB vrij |
| **A4.W** verkeerde pincode | `Onjuiste pincode. Niets gewist.` |
| **A4.W** niet bevestigd | `Niet bevestigd. Niets gewist.` |
| **A4.W** fabrieksreset | 5/5 stappen: Wi-Fi uit → versterker stil → RAM-geheimen gewist → partitie gewist → **elke byte `0xFF` geverifieerd** → herstart |
| **A4.W** na herstart | **Nieuwe** code `BE34-5FE2-8C77-36C3`, naam `Uhura-BE34`, kring terug op `thuis`, NVS weer alleen de nieuwe seed en standaardinstellingen |

**Aandachtspunt voor B4b:** na Wi-Fi-init is nog **64 KB** interne heap vrij, en `esp_wifi_start` en de sockets nemen daar nog van af. B4b meet de heap na verbinden en tijdens een gesprek. Wordt het krap, dan zijn de opties: de B1-arena (`loopback_peer_core`) en de B3-recorder alleen in hun eigen stap reserveren, en minder Wi-Fi RX-buffers.

**Wi-Fi-diagnose `[S]` (toegevoegd 2026-12-05):**
- **Wat het doet:** een blokkerende scan op 2,4 GHz. De herverbindpogingen worden zolang gepauzeerd en daarna hervat.
- **Wat het toont:** RSSI, kanaal, beveiliging en SSID. Het ingestelde netwerk wordt gemarkeerd. Wijkt de naam alleen in hoofdletters af, dan stelt de scan de juiste naam voor.
- **Uitleg bij reden 201:** is het ingestelde netwerk niet zichtbaar, dan legt de scan uit waarom (5 GHz, een verborgen SSID, of te ver weg).
- **Gemeten:** het ingestelde `HT50` gaf reden 201 (`NO_AP_FOUND`). De scan zag maar **één** netwerk (`OETELX`, −87 dBm, kanaal 8). Dat wijst op een **ontbrekende externe antenne** (WROVER-**IE**, zie §1.1) en/of een netwerk dat alleen op 5 GHz zendt.
- **Audio:** liep tijdens de scan ongestoord door (`TX = RX`, `err = 0`).
- **A4.0 Wi-Fi bevestigd:** met `Cleanfield Wifi` (ingesteld door de gebruiker via de terminal): `VERBINDEN → VERBONDEN`, IP `192.168.2.19`, RSSI **−92 dBm**, intern heap 63 KB vrij na verbinden. Na een reset verbindt het kastje vanzelf opnieuw met de gegevens uit NVS.
- **Zonder antenne is de verbinding marginaal:** in een volgende boot lukte verbinden niet, en de scan vond 0 netwerken. De gebruiker ziet met andere apparaten meerdere netwerken, onder meer `HT50` (2,4 GHz-compatibiliteitsmodus); de ESP32 ziet hooguit het sterkste. **Voor B4b (live spraak) eerst de externe 2,4 GHz-antenne aansluiten.** Op −92 dBm is pakketverlies te verwachten.
- **Vondst:** de postnaam bleek onleesbaar (`@^\h^H1bH@w`). Dat zijn allemaal printbare ASCII-tekens, dus de validatie liet ze door. De oorzaak is niet vastgesteld; mogelijk zijn tekens uit de terminal (minicom) als invoer binnengekomen. Herstel met `[n]`. Start minicom met `-o`, zodat het geen modem-initstring stuurt.
- **Werkwijze:** flashen en monitoren gaat ook vanuit WSL (`usbipd attach --wsl --busid 1-4` → `/dev/ttyUSB0` → `pixi run esp-flash-monitor`).

**Nog door gebruiker te controleren:**
- `[w]` met het echte netwerk: verbinden, IP-adres en RSSI, opnieuw verbinden na een reset;
- de fabrieksreset geeft geen hoorbaar geluid.

### Stap B5 — Knoppenpaneel (`MCP23017`) & adresseerbare LEDs (`WS2812B`)

#### Stap B5 — Ontwerp (goedgekeurd 2026-12-05)
**Besluit:** knoppen via de `MCP23017` (alleen invoer), statuslampjes als een **`WS2812B`-keten** op één ESP-pin, en de rode **MIC AAN** als **losse, domme LED**.

Waarom WS2812:
- Er blijven tot **14 knoppen** over.
- Kleur en helderheid worden instellingen in plaats van soldeerkeuzes:
  - een **nachtstand** naast het bed;
  - een palet voor **kleurenblinden**;
  - **grote** 8 mm LEDs of arcadeknoppen met een LED-ring.

Waarom rood apart: het privacylampje mag nooit liegen. Een WS2812-keten is serieel: één kapotte LED of verbinding verstoort alles erachter, en de kleur is alleen software. De rode LED schakelt op hetzelfde punt in de code waar de microfoon opengaat (`TRANSMITTING` of `AUTO_REPLY_TX`, zie `DESIGN_CARE_LISTEN.md` §4.5).

**Datasheet-feiten** (in `docs/datasheets/`):
- `MCP23017` **Rev. D (DS20001952D, juni 2022)**: **GPA7 en GPB7 zijn "Output only"** (tabel 2-1, §3.5.1). Rev. C (2016) noemde ze nog I/O. Er komt dus nooit een knop op.
  - `IODIR` 1 = ingang (POR 0xFF). Interne pull-up: 40–115 µA bij V<sub>DD</sub> = 5 V en pin aan GND (D070); bij 3,3 V iets zwakker. Dat is ruim genoeg voor een knop op een korte draad.
  - Per pin max. 25 mA, VSS max. 150 mA.
  - **A0–A2 en RESET "must be externally biased"**: A0–A2 aan GND (adres `0x20`), RESET met 10 kΩ naar 3V3.
- `WS2812B`:
  - voeding 3,5–5,3 V, DIN V<sub>IH</sub> = 0,7·V<sub>DD</sub>;
  - **GRB**, MSB eerst, reset > 50 µs (wij gebruiken 300 µs, ook goed voor nieuwere varianten);
  - **geen stroom per LED in de datasheet** → wordt een boardparameter die we in B5b meten.
- `74AHCT1G125`: TTL-ingang (V<sub>IH</sub> 2 V bij 5 V), dus een 3,3 V → 5 V-omzetter voor DIN.

**Elektrisch (Louder-bring-up):**
| Wat | Aansluiting |
|---|---|
| Knoppen | tussen `GPx` en GND, interne pull-up (actief laag) |
| Rode MIC AAN | anode via 470 Ω naar 3V3, kathode aan **GPA7** (actief laag) |
| Ongebruikte pinnen | **ingang met pull-up**, zodat een later gesoldeerde knop niets kortsluit. Uitgang zijn alleen de MIC-LED, GPA7 en GPB7 (hoog = uit). |
| I²C | `0x20` op `SDA=21` / `SCL=27`, 4,7 kΩ pull-ups (H9 heeft geen pull-ups) |
| WS2812-data | **GPIO12** (header H2), via 74AHCT1G125 naar 5 V-niveau, 330 Ω in serie. GPIO12 is een strapping-pin, maar de interne pull-down houdt hem laag bij het opstarten (3,3 V flash, correct). |
| WS2812-voeding | **5 V uit USB** (niet de 3V3 van H2), 470–1000 µF |

**Software, core/ (puur, host-getest):**
- `panel_map.h`:
  - `ExpanderPin` (0–7 = GPA, 8–15 = GPB), `ExpanderPortBits`, `PanelPinMap` (knoppen met rol `PERSON`/`ALL_CALL` en kanaal, plus `mic_led_pin`);
  - `PanelPinMap_validate()` (niet op GPA7/GPB7, geen dubbele pinnen, max. 14);
  - registerbeelden (`IODIR`, `GPPU`, `OLAT`) en actief-laag decoderen.
- `panel_input.h`: `PanelInput_Owned` ontdendert **per knop** (2 gelijke metingen van 20 ms, dus 20–40 ms) en geeft `pressed`/`released`/`held`.
  - **Fail-safe:** `PanelInput_feed_lost()` laat alles los als de expander niet leesbaar is, zodat een spreekknop nooit "blijft hangen" met de microfoon open.
- `panel_leds.h`:
  - `PanelLedLayout` (positie in de keten → persoon/netwerk/ongebruikt) en `PanelPalette` (standaard: online groen, praat geel, netwerk blauw, lampentest wit);
  - `PanelLeds_render()` = toestand → kleur → helderheid → **stroomplafond**;
  - `LedFrame_encode_grb()`.
  - **Eén LED per persoon:** uit = niet bereikbaar, groen = bereikbaar, geel = praat nu (geel wint).
  - Het hele frame (max. **21 LEDs**) past in de 512 RMT-symbolen. Een flash-write kan het verzenden dus niet halverwege onderbreken (invariant #3).
  - **Stroomplafond:** één schaalfactor voor het hele frame, dus de tint blijft gelijk. Bewezen: na één stap is de schatting ≤ het budget (zie `panel_leds.c`).

**Gepland B5b (platform):**
- `Mcp23017_Owned` op `I2cBus_Owned`: eerst `OLAT` = alles uit, dan `IODIR`/`GPPU`.
- Knoppen lezen elke frame (2 bytes, ongeveer 0,5 ms op 100 kHz). `OLAT` alleen schrijven bij een wijziging.
- Elke seconde `IODIR` teruglezen; wijkt het af (reset of spanningsdip), dan opnieuw initialiseren.
- `LedStrip_Owned` op RMT. Menu `[e]`: scan, lampentest, LEDs één voor één doorlopen, live knoppen, en de stroom meten.

**Gepland B5c (integratie):**
- knop *n* ingedrukt houden = alleen tegen persoon *n*; loslaten = terug naar ALLEN;
- elke knop breekt een luistervenster af en antwoordt de beller;
- groen volgt de baken, geel de binnenkomende spraak, rood de microfoon;
- lampentest van 300 ms bij het opstarten.

#### Stap B5a — Resultaat (2026-12-05)
- Drie nieuwe core-modules met tests `test_panel_map`, `test_panel_input` en `test_panel_leds`.
  - Linux **22/22**, ook in Debug met asserts aan.
  - Windows-crossbuild **22/22** `.exe`.
  - ESP32-firmware bouwt met `-Wsign-conversion`, zonder waarschuwingen.
- **Vondst door de property-test:** deling door nul in het stroomplafond, bij een donkere keten met een budget onder de ruststroom. Opgelost: dan is er niets te schalen.
- De dubbele bronregels in `firmware/esp32/components/uhura_core/CMakeLists.txt` zijn opgeruimd.

#### Stap B5b — Uitvoering (2026-12-05, gebouwd vóór het solderen)
**Nieuw (platform):**
- `expander_mcp23017_esp32.c`: `Mcp23017_Owned` op de gedeelde `I2cBus_Owned`.
  - Registeradressen uit tabel 3-1 (BANK = 0): IODIR 00h, IPOL 02h, GPINTEN 04h, IOCON 0Ah, GPPU 0Ch, GPIO 12h, OLAT 14h. Elk A/B-paar gaat in één burst van 2 bytes.
  - Init: `IOCON = 0x00` → OLAT (alles uit) → GPPU → IPOL = 0 → GPINTEN = 0 → IODIR, daarna IODIR teruglezen.
  - `Mcp23017_check()` (elke seconde) stelt de chip opnieuw in na een reset en behoudt daarbij de stand van de rode LED.
- `i2c_bus_esp32.c`: `I2cDevice_write_regs` / `I2cDevice_read_regs` (burst, max. 4 bytes).
- `led_strip_esp32.c`: `LedStrip_Owned` op één RMT-kanaal van 20 MHz.
  - T0H 8 / T0L 17 / T1H 16 / T1L 9 ticks, dus exact 0,40 / 0,85 / 0,80 / 0,45 µs (static_asserts).
  - Het RMT-geheugen is groot genoeg voor het hele frame, en er zit ≥ 300 µs reset tussen frames.
- `bringup_b5_panel.c`:
  - **boot:** detectie + lampentest van 300 ms;
  - **`[e]`:** live paneeltest (knopgebeurtenissen; de rode LED en de LED van die persoon volgen de knop);
  - **`[E]`:** LED-rondgang + stroommeting op LED 1 (rood, groen, blauw elk 5 s vol), om de **aangenomen** 20 mA per kleur te vervangen;
  - supervisie elke 1 s, en fail-safe loslaten als de expander onleesbaar wordt.
- **Boardprofiel:**
  - `panel_map` (GPA0–4 persoon 1–5, GPA5 iedereen, GPA7 rode LED) en `led_layout` (LED 0 netwerk, LED 1–5 persoon 1–5) op GPIO12;
  - budget USB 60 mA, DC 300 mA;
  - helderheid 64/255.
- Het paneel draait in B5b **buiten** de intercom (`[t]` stopt de intercom, daarna `[e]`/`[E]`). De integratie in de intercom is B5c.

**Getest op hardware zonder paneel:**
- `MCP23017 op 0x20: niet gevonden (geen ACK)`. Er volgt geen crash; SW4 en UART werken gewoon.
- Herhaald `[e]` zoekt het paneel opnieuw zonder het I2C-device dubbel aan te melden.
- WS2812 op GPIO12: alle frames verstuurd, 0 TX-fouten.
- Het stroomplafond grijpt in bij de lampentest: wit op 64/255 voor 6 LEDs is geschat ±90 mA, en wordt begrensd tot **59 mA** (budget 60 mA op USB).
- De versterker bleef in PLAY met 0 faults; de I²C-scan toont nog steeds alleen 0x2D.

**Vondsten tijdens het nalezen (opgelost vóór de test):**
- Als de MCP wel ACK't maar de terugleescontrole faalt, zou de poll een niet-geïnitialiseerde `PanelInput` voeden: een assert-crash. Nu wordt de ontdenderaar geïnitialiseerd zodra de pintabel geldig is.
- Bij opnieuw zoeken werd het I2C-device steeds opnieuw aangemeld: een geheugenlek per `[e]`. Nu doet `Mcp23017_check` het herstel.

**Nog te doen op hardware (na het solderen):**
- **A5.1:** `[e]`: elke knop geeft precies 1× `INGEDRUKT` en 1× `LOS`; de rode LED en de LED van die persoon volgen de knop.
- **A5.2:** de lampentest bij het opstarten is zichtbaar; `[E]` doorloopt de LEDs in de juiste volgorde en kleur (GRB klopt).
- **A5.3:** de expander loskoppelen tijdens `[e]`, terwijl een knop is ingedrukt: binnen 20 ms `ALLE ingedrukte knoppen losgelaten`. Opnieuw aansluiten: binnen 1 s `opnieuw ingesteld`.
- **A5.4:** `[E]`: de stroom per kleur meten en in `led_current` zetten.

#### Stap B5c — Ontwerp (goedgekeurd 2026-12-05) en uitvoering
**Vier besluiten** (allemaal volgens advies):
- **A:** de knop van iemand die offline of niet gekoppeld is, geeft een **bonk** en de microfoon blijft dicht.
- **B:** een kapotte rode LED of een ontbrekend paneel blokkeert het welzijnsvenster **niet**. Ma kunnen horen in nood gaat voor; de fout wordt gelogd.
- **C:** knop → persoon is een **expliciete, lokale koppeling in NVS** (besluit 4), nooit de ontdekvolgorde.
- **D:** bij twee knoppen tegelijk **wint de eerste**.

**core/ (puur, host-getest):**
- `talk_arbiter.h`: één beslisser voor SW4 en alle paneelknoppen.
  - Uitkomst `START` (doelen, eventueel "venster afbreken"), `STOP`, `REJECT_UNREACHABLE` of `IGNORED_BUSY`.
  - Elke knop tijdens een welzijnsvenster antwoordt **alleen de beller**, ook de knop van een persoon die offline is.
  - Paneel kwijt tijdens spreken stopt alleen een gesprek dat door het paneel is gestart, nooit SW4.
  - Vervangt de losse vlaggen `care_answering` en de All-Call-herstelcode uit B4c. SW4 kiest bij elke druk opnieuw "iedereen" (of de `[1]`–`[9]`-selectie, die nu apart in `sw4_targets` staat, zodat een antwoord aan een beller die selectie niet overschrijft).
- `duplex_gate`: `CHIME_PATTERN_UNREACHABLE`: 200 ms, G4 (392 Hz) → C4 (261,6 Hz), laag en duidelijk geen oproep.
  - Met fades van 5 ms, alleen in de stand LISTENING, en de microfoon gaat nooit open.
- `node_config`: `channel_node[14]` + `channel_bound_mask`, met `NodeConfig_bind_channel()`. Eén persoon kan maar op één knop staan.

**Platform:**
- **NVS:** de sleutels `btn_mask` (u16) en `btn_nodes` (blob van 14 × 8 B). Bestaande kastjes zonder deze sleutels krijgen "niets gekoppeld"; een fabrieksreset wist ze mee (invariant #7).
- **Menu `[b]`** (alleen met de intercom gestopt, invariant #3): `3 2250-4DF2-BCA4-B047` koppelt knop 3, `3 -` maakt hem los. `[i]` toont de koppelingen.
- **Intercomlus:** `handle_sw4` → `handle_panel`. Eerst de losgelaten knoppen, dan de ingedrukte, zodat wisselen in één meting werkt. Daarna `tick`, en daarna `update_panel_leds` **vóór** `drain_tx`, zodat het rode lampje brandt voordat het eerste pakket van die frame vertrekt.
- **LEDs:** groen = online, geel = nu hoorbaar (`IntercomCore_audible_talkers`), blauw = wifi verbonden + multicast aangemeld, rood = `TRANSMITTING`/`AUTO_REPLY_TX`.
  - De keten wordt alleen geschreven bij een ander frame, de rode LED alleen bij een andere stand.
  - Het budget wordt elke seconde ververst (USB ↔ DC), niet elke frame (dat zou een ADC-meting per frame zijn).
  - Bij het stoppen van de intercom gaat alles uit.
- **Statusregel** (elke 5 s): `paneel: OK | I2C lezen gem/piek us | leesfouten | herstel | fail-safe | LED-frames (fout)`.

**Tests:**
- `test_talk_arbiter`: de eerste knop wint, weigeren als iemand niet gekoppeld of offline is, het welzijnsvenster met elke knop, SW4-selectie, fail-safe, en onderscheid tussen knoppen.
- `test_duplex_chime`: de bonk zonder plop of tik, laag (≈131 nuldoorgangen), en niet tijdens spreken.
- `test_node_config`: koppelen, dubbele persoon, opnieuw koppelen, losmaken, bereik, en wipe.
- Resultaat: Linux **23/23** (ook in Debug met asserts aan), Windows **23/23**, ESP32-build zonder waarschuwingen.

**Op het board (zonder paneel, 2026-12-05):**
- De intercom start vanzelf; de statusregel toont `paneel: niet aangesloten | LEDs: actief (0 fouten)`.
- `[b]` `1 2250-4DF2-BCA4-B047` → `Knop 1 -> 2250-4DF2-BCA4-B047`. Na `[T]` (herstart van de intercom) en `[i]` is de koppeling er nog.
- **Wifi niet getest:** "Cleanfield Wifi" was niet in de lucht. De scan zag 7 andere netwerken (sterkste −59 dBm), dus de radio werkt; het ligt aan het netwerk, niet aan B5.
  - Daardoor nog niet getest: het blauwe netwerklampje, en SW4 via de beslisser met echte posten.

**Nog te doen op hardware:**
- **A5.0** (kan zonder paneel): met wifi en `uhura.exe` een SW4-gesprek plus een welzijnsoproep met antwoord via SW4. Dat is de regressietest van de beslisser.
- **A5.5–A5.10** na het solderen, zie het ontwerp: spreken per persoon, groen/geel/rood, welzijnsvenster via een paneelknop, paneel los tijdens spreken, en de bonk.


---

## 5. Actuele Status & Exacte Hervat-Gids (Van Stap B1 ✅ naar Stap B2)

### 5.1 Wat er nu gebouwd en op echte hardware geverifieerd is
- **Fysiek testboard op werkbank:** Sonocotta Louder-ESP32 Rev H9 (`CH340C` op Windows `COM8`, `MAC e0:8c:fe:b8:10:f4`, `ESP32-D0WD-V3` silicon revisie `v3.1`, `8 MB` QIO Flash @ `80 MHz`, `8 MB` Quad PSRAM @ `80 MHz`, `VDD_ADC` op USB-C = `4,95 V`, `AMP_FAULT#` = `1`).
- **Bestaande modules in repo:**
  - `include/platform/esp32/board_profile.h` & `power_sense_esp32.h`
  - `src/platform/esp32/boards/board_louder_esp32_h9.c` & `board_uhura_custom_proto.c`
  - `src/platform/esp32/board_safe_boot.c`, `power_sense_esp32.c` & `main_esp32.c`
  - `firmware/esp32/` (`CMakeLists.txt`, `partitions.csv`, `sdkconfig.defaults`, `boards/*.defaults`, `components/libopus/` met zero-VLA PSRAM-pseudostack, `components/uhura_core/`, `components/uhura_esp32_hal/` en `flash_com.ps1`).
- **Commando's om direct weer te bouwen en flashen:**
  - Bouwen vanuit WSL (`~3 s` incrementeel):
    ```bash
    pixi run esp-build-louder
    ```
  - Flashen + live seriële monitor vanuit Windows PowerShell (detecteert `CH340` automatisch of geef `-Port COM8`):
    ```powershell
    pwsh -NoProfile -ExecutionPolicy Bypass -File firmware\esp32\flash_com.ps1 -Port COM8
    ```
  - Bring-up menu gescript testen (toetsen na 8 s, 2 s uit elkaar; in een echte console worden toetsen ook live doorgestuurd):
    ```powershell
    pwsh -NoProfile -ExecutionPolicy Bypass -File firmware\esp32\flash_com.ps1 -Port COM8 -MonitorSeconds 46 -SendKeys "c4+-mfxr"
    ```
  - Alleen live seriële monitor openen zonder opnieuw te flashen:
    ```powershell
    pwsh -NoProfile -ExecutionPolicy Bypass -File firmware\esp32\flash_com.ps1 -Port COM8 -MonitorOnly
    ```

### 5.2 Checklist voor de eerstvolgende sessie: Uitvoering van Stap B2 (`TAS5805M` Sound Chip)
Zodra we verdergaan, voeren we **Stap B2** uit in deze volgorde (ontwerp hierboven in §1.2 & §4 Stap B2 is al vastgelegd):
1. **Hardware check vooraf:** Passieve luidspreker(s) aansluiten op BTL-schroefklemmen `U10` / `U11` (**nooit** een speakerklem met `GND` verbinden!). Op alleen USB-C (`~4,95 V`) begrenst onze code het volume automatisch op `<= 25%` (`-24 dB`); met 12 V DC adapter mag hoger getest worden.
2. **Te schrijven C-modules (conform `AGENTS.md` regels):**
   - `include/platform/esp32/i2c_bus_esp32.h` + `src/platform/esp32/i2c_bus_esp32.c` (`I2cBus_Owned` op `GPIO21`/`GPIO27`, `100 kHz`, interne pull-ups aan, met veilige adres-scanner `0x08..0x77`).
   - `include/platform/esp32/audio_i2s_esp32.h` + `src/platform/esp32/audio_i2s_esp32.c` (`I2S0` Full-Duplex `48 kHz`, `2 × 32-bit` slots, `BCLK=26`, `WS=25`, `DOUT=22`, `DIN=13`, interne DMA-SRAM, stuurt continu digitale `0`-samples in rust zodat de `TAS5805M`-PLL nooit zijn klok verliest).
   - `include/platform/esp32/amp_tas5805m.h` + `src/platform/esp32/amp_tas5805m.c` (strikte klok-vóór-`PDN#`-hoog sequentie op `GPIO33`, `DIE_ID 0x67` verificatie, `FAULT_CLEAR 0x78`, `DIG_VOL_CTL 0x4C` met `PowerSense_read` USB-C begrenzing, en Hi-Z ↔ Play sturing).
3. **Verificatie op `COM8`:** I²C-adres van `TAS5805M` bevestigen, controleren op **nul opstart-plop**, en met een druk op knop **`SW4` (`GPIO0`)** (of toets `[c]` op UART) de eerste pop-vrije 2-toons UHURA-chime uit de luidsprekers laten klinken! Daarna door naar **Stap B3** en **Stap B4** (Wi-Fi + `LAN_BEACON` live gesprek met Windows 11 & Linux).
