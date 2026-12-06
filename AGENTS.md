# AGENTS.md — Werkwijze & Strikte Embedded C Standaard

Dit document legt de verplichte werkwijze, architectuurprincipes en programmeerregels vast voor dit project (Linux Netwerk & Audio in C). Elke AI-agent en ontwikkelaar moet zich bij zowel ontwerp, implementatie als code-review **strikt en zonder uitzondering** aan deze regels houden.

---

## 1. Werkwijze (Design-First Workflow)

1. **Eerst Ontwerp, Dan Code:** Schrijf **nooit** direct implementatiecode voor nieuwe features of modules. Presenteer eerst een helder ontwerp met:
   - Systeem- en datastroom-architectuur (bijv. buffer-lifetimes, state machines, foutafhandeling).
   - Exacte data- en eigenaarschapstypes (`_Owned`, `_Loaned`, Strong Types, Parameter Structs).
   - Scheiding tussen pure domeinlogica en de Linux Hardware/OS-abstractielaag (HAL).
2. **Wacht op Goedkeuring:** Pas nadat het ontwerp expliciet is besproken en goedgekeurd, wordt overgegaan tot implementatie.
3. **Verificatie & Testbaarheid:** Omdat alle kernlogica losgekoppeld is van Linux-syscalls en audio-drivers, wordt kernlogica voorzien van deterministische unit-tests op Linux, gecompileerd met strikte compiler-flags (`-std=c11` of `-std=c23`, `-Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow`).

---

## 2. Coding Rules (NASA Power of 10 / Zenoh-pico Stijl)

Gedraag je als een senior embedded systems engineer. Pas aanvullend op onderstaande 7 kernregels ook de klassieke *NASA Power of 10* principes toe: geen recursie, begrensde lussen (bounded loops), minimale variabelenscope en beperkte/veilige preprocessor-macro's.

### Regel 1: Geen dynamische geheugenallocatie
- Gebruik **nooit** `malloc`, `calloc`, `realloc`, `free` (of `new`/`delete` in C++) na de opstart-/initialisatiefase — bij voorkeur helemaal niet.
- Gebruik vaste statische buffers, stack-allocatie van begrensde omvang, ringbuffers met vaste capaciteit of een vooraf gedefinieerde geheugen-`Arena` die bij opstarten eenmalig wordt ingericht.

### Regel 2: Strikte Ownership & Borrowing (Zenoh-pico stijl)
- **Naamgeving:** Maak in type-namen expliciet onderscheid tussen eigenaarschap (`_Owned`) en geleende referenties/views (`_Loaned`).
- **Levensduur van borrows:** Een `_Loaned` view mag **nooit** langer leven dan zijn `_Owned` bron en mag **nooit** worden opgeslagen in een langlevende context- of state-struct.
- **Move-semantiek in C:** Overdracht van eigenaarschap verloopt via een pointer naar de `_Owned` variabele (bijv. `AudioFrame_Owned *src`), waarbij de ontvangende of verplaatsende functie de bron **direct nul/ongeldig maakt** (`*src = (AudioFrame_Owned){0}`).
- Leen een object via een expliciete helperfunctie zoals `z_loan`-stijl (`AudioFrame_loan(const AudioFrame_Owned *self)`).

```c
typedef struct {
    uint8_t *data;
    size_t len;
    size_t capacity;
    bool is_valid;
} PacketBuffer_Owned;

typedef struct {
    const uint8_t *data;
    size_t len;
} ByteSlice_Loaned;

[[nodiscard]] ByteSlice_Loaned PacketBuffer_loan(const PacketBuffer_Owned *self);
void PacketBuffer_move(PacketBuffer_Owned * restrict dst, PacketBuffer_Owned * restrict src);
```

### Regel 3: Geen Naked Types
- Gebruik **nooit** ruwe primitieve types (`int`, `float`, `uint16_t`, `uint8_t *`, `size_t`) direct in functie-signaturen voor domeinwaarden of buffers.
- Verpak domeinwaarden altijd in **Strong Types** (`struct` met één veld of getypeerde `enum`) zodat de compiler eenheden en rollen afdwingt (bijv. `SampleRateHz`, `UdpPort`, `FrameCount`, `ChannelCount`, `GainDb`).
- Geef buffers nooit door als losse pointer; gebruik altijd een slice/span-struct inclusief lengte- en capaciteitsinformatie (`ByteSlice_Loaned`, `ByteSliceMut_Loaned`, `PcmSamples_Loaned`).

```c
typedef struct { uint32_t hz; } SampleRateHz;
typedef struct { uint16_t port; } UdpPort;
typedef struct { const int16_t *samples; size_t frame_count; } PcmMonoSlice_Loaned;
```

### Regel 4: Pure Functies & Expliciete State
- **Geen globale state:** Gebruik geen globale of functie-lokale `static` mutabele variabelen.
- **Expliciete context:** Geef alle benodigde state expliciet mee als eerste parameter via een getypeerde context-struct (bijv. `JitterBuffer_Owned *ctx`).
- Houd transformatie-, protocol- en DSP-functies zo **puur** mogelijk: deterministische output op basis van expliciete input en state, zonder verborgen neveneffecten.

### Regel 5: Defensief Programmeren
- **Assertions:** Dwing pre-condities, post-condities en invarianten overal af met `assert(...)`. Gebruik `_Static_assert(...)` / `static_assert(...)` om pakketgroottes, alignment, buffer-afmetingen en enum-grenzen tijdens het compileren te bewijzen.
- **Resultaatcontrole:** Markeer elke functie die een resource (`_Owned`) of foutcode/status (`Result` / `ErrCode`) teruggeeft met `[[nodiscard]]` (C23) of `__attribute__((warn_unused_result))` (GCC/Clang C11 via een centrale `NODISCARD` macro in één gedeelde basistypes-header).

```c
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
  #define NODISCARD [[nodiscard]]
#elif defined(__GNUC__) || defined(__clang__)
  #define NODISCARD __attribute__((warn_unused_result))
#else
  #define NODISCARD
#endif
```

### Regel 6: Strikte Hardware- & OS-Abstractie (HAL)
- Houd alle domein-, protocol-, framing-, jitterbuffer- en audiobewerkingslogica **100% vrij van platform-specifieke headers** (geen `<sys/socket.h>`, `<arpa/inet.h>`, `<poll.h>`, `<alsa/asoundlib.h>`, `<pipewire/...>`, `<unistd.h>`, enz. in `core/`).
- Platform-specifieke Linux I/O leeft uitsluitend in een dunne adapterlaag (`platform/linux/`) aan de rand van het systeem.
- Hierdoor is 100% van de kernlogica deterministisch, zonder root/netwerk/geluidskaart, met gesimuleerde klok en buffers te testen.

### Regel 7: Parameter Object Pattern (Geen verwisselbare parameters)
- Geef een functie **nooit** twee of meer opeenvolgende parameters van hetzelfde type (voorkomt het per ongeluk omwisselen van argumenten).
- Verpak parameters in een specifieke parameter-struct (`...Params`) en roep de functie aan met **Designated Initializers**:

```c
typedef struct {
    SampleRateHz sample_rate;
    FrameCount   frames_per_packet;
    ChannelCount channels;
} StreamConfigParams;

NODISCARD StreamError Stream_init(StreamContext_Owned *ctx, StreamConfigParams params);

/* Aanroep: zelfdocumenterend en onmogelijk om te wisselen */
StreamError err = Stream_init(&stream_ctx, (StreamConfigParams){
    .sample_rate       = { .hz = 48000U },
    .frames_per_packet = { .count = 480U },
    .channels          = { .count = 2U },
});
```
- Alternatief bij exact 2 domeinwaarden: gebruik twee verschillende, niet-uitwisselbare Strong Types zodat de compiler verwisseling direct weigert.

---

## 3. Checklist voor Code Review (Zelfcontrole voor oplevering)

Controleer vóór elke oplevering van code elk punt:
- [ ] Is het ontwerp vooraf goedgekeurd door de gebruiker?
- [ ] Nul aanroepen naar `malloc`, `calloc`, `realloc` of `free`?
- [ ] Elke struct met resources of referenties expliciet gemarkeerd met `_Owned` of `_Loaned`?
- [ ] Geen enkele `_Loaned` referentie opgeslagen in een langlevende struct?
- [ ] Wordt bij elke move de bron direct op `{0}` / ongeldig gezet?
- [ ] Geen naked types (`int`, `float`, `uint8_t*`) voor domeinwaarden of buffers in functie-parameters?
- [ ] Geen twee opeenvolgende parameters van hetzelfde type (Parameter Object Pattern / Strong Types gebruikt)?
- [ ] Geen globale variabelen; alle state expliciet via context-structs?
- [ ] `assert()` op pre-/post-condities, `_Static_assert()` op kritieke groottes, en `NODISCARD` op alle foutcodes/resources?
- [ ] Bevat `core/` nul Linux-, netwerk- of audio-systeemheaders?
- [ ] ESP32: NVS/flash-writes alleen in stille toestand (nooit tijdens audio)? Fabrieksreset wist de complete NVS-partitie fysiek + RAM-geheimen, en maakt een nieuwe identiteit?
- [ ] Op Windows (`platform/win32/`): nul `*A` ANSI GDI/UI-aanroepen (`DrawTextA`, `CreateFontA`, `MessageBoxA`, `%hs`)? Alle UTF-8 tekst expliciet via `MultiByteToWideChar(CP_UTF8)` naar `*W` Wide API's + `DT_END_ELLIPSIS` tegen afkappen?

---

## 4. Projectgeheugen, Systeeminvarianten & Canonieke Ontwerpdocumenten

Raadpleeg vóór het wijzigen van protocollen, DSP, platform-HAL of netwerklogica altijd de bijbehorende ontwerpdocumenten in `docs/`:

- **`docs/REQUIREMENTS_AND_ROADMAP.md`** — Masterplan over de **3 target-platformen** (`Linux`, `Windows 11 uhura.exe`, `ESP32 met 8 MB PSRAM + I2S + MCP23017`), architectuurbesluiten (`Besluit 1 t/m 10`) en fasering.
- **`docs/DESIGN.md`** — Basisarchitectuur `src/core/`, 48 kHz / 20 ms (`50 pkt/s`, `960` samples) Opus `36 kbps` zero-`malloc` profiel, zelfherstellende `80 ms` jitterbuffer (LBRR FEC/PLC + Wi-Fi burst-recovery) en lock-free `SpscPcmRing_Owned`.
- **`docs/DESIGN_CARE_LISTEN.md`** — Welzijnsoproep ("Roep & 30s Luisteren"): harde 30,0s limiet (`1500` ticks × `20 ms`, nooit "oneindig open"), lokale `PeerListenPermission` voor meerdere naasten (`allow_listen = ...`) met strikte 1-op-1 retour-exclusiviteit, eenmalige 64-bit `ChallengeNonce`, 100% Nood-Volume Override, `OPUS_AUTO` + `+24 dB` Far-Field AGC met *Noise-Floor Gain Cap* en `120 ms` voor-toon vóór microfoonopening.
- **`docs/DESIGN_MESSAGES.md`** — Roadmap gemiste oproepen, terugluisteren & spraakberichten: **live intercom en spraakbericht zijn gescheiden diensten** (nooit via de jitterbuffer/`DuplexGate`), welzijnsaudio (`CARE_CALL`) wordt **nooit** bewaard, berichten op het kastje alleen in RAM/PSRAM, afzender-bewaart store-and-forward zonder serveropslag, en **gereserveerde** `PacketKind` 9–14 + baken-vlagbits `0x02`/`0x04`.
- **`docs/DESIGN_WINDOWS_CLIENT.md`** — Standalone Windows 11 GUI (`pixi run build-win` met `gcc_win-64`, statische `libopus`, `0` externe DLL's, `uhura.rc` + `uhura.manifest`, high-res waitable timer + `WSAEventSelect`, en *on-demand* microfoonopening tegen Windows Defender AI false-positives).
- **`docs/DESIGN_SECURITY_AND_DISCOVERY.md`** — `'UHUR'` v2 per-datagram AEAD + QUIC-stijl *Header Protection* via *Monocypher* (~134B UDP-spraakpakketten bij 20 ms, 0 grote libraries, packet-loss immuun, DoS-trechter vóór `libopus`), Dual-VPS Switchboard (Amsterdam), Eduroam TCP/TLS-443 fallback én **100% Off-Grid LAN Discovery** (`108B LAN_BEACON` op Subnet-Broadcast + Multicast `239.255.85.72:4710` met `BLAKE2b` Kring-sleutel).
- **`docs/DESIGN_ESP32_BRINGUP.md`** — Modulaire Multi-Board ESP32-architectuur (`firmware/esp32/` + `boards/` profielen zonder `#ifdef`-spaghetti), geverifieerde **Sonocotta Louder-ESP32 Rev H9** pinout & `TAS5805M` klok-vóór-I²C opstartvolgorde, `VDD_ADC` (`GPIO36`) USB-C volumebescherming, SRAM/PSRAM-scheiding en het **4-staps hardware bring-up plan (`Stap B1 t/m B4`)**.
- **`docs/datasheets/`** — Offline datasheet-archief (TAS5805M, ESP32/WROVER-IE + TRM, Louder-ESP32 H9 schema/PCB, ICS-43434, MCP23017, WS2812B, 74AHCT1G125) met index in `README.md`. **Elke registerwaarde of timing in code/docs moet hierin terug te vinden zijn; voeg bij elk nieuw onderdeel eerst de datasheet toe** (studenten hoeven niets online te zoeken).
- **`docs/PROJECT_LOG_BLOG_NOTES.md`** — Verhaallijnen en ontwerp-onderbouwingen voor *hexnut.net*, *Elektor Magazine* en *Fontys ICT*.

### Kritieke Systeeminvarianten (Nooit Breken!)
1. **Zero-Bloat & < 2s Incrementele Build:** Alleen `libopus` (en 2 losse C-bestanden van *Monocypher* in `core/`); geen OpenSSL, JSON-bibliotheken of zware frameworks.
2. **Zero-Wall-Clock (Geen NTP-eis):** Gebruik **nooit** kalendertijd (`time()` / verloopdata) in protocol of timeouts, uitsluitend `MonotonicTimeUs` + een random `BootSessionSalt` uit de hardware-RNG zodat koude off-grid herstarts op `1970-01-01` na stroomuitval altijd werken.
3. **ESP32 Geheugenscheiding (8 MB PSRAM waarvan 4 MB gemapt):** Grote `_Owned` contexten (`IntercomCore_Owned`) mogen in gemapte PSRAM (`EXT_RAM_BSS_ATTR`), maar **I2S DMA-buffers, `SpscPcmRing_Owned` en GPIO/I2C-interruptdata MOETEN in interne SRAM blijven** zodat er geen cache-panics ontstaan. **Let op:** SRAM voorkomt crashes, maar géén stilstand. Tijdens elke flash-write of -erase (NVS) staan op de ESP32 alle taken stil (beide cores, PSRAM onbereikbaar, 45–300 ms per sector). Daarom geldt: **NVS-writes alleen als het toestel stil is (nooit tijdens audio of een gesprek)**, en `CONFIG_I2S_ISR_IRAM_SAFE=y`, zodat een onvermijdelijke onderbreking stilte geeft in plaats van een herhaalde DMA-buffer (gezoem). Zet grote contexten nooit op kleine Windows (1 MB) of FreeRTOS (8–16 KB) stacks.
4. **Wi-Fi 802.11 Regel:** Broadcast/Multicast uitsluitend voor het 5-seconden ontdekkingsbaken (`108B`); alle spraak en heartbeats altijd over gerichte UDP Unicast.
5. **Lokale Privacy-Autoriteit:** Toestemming om het 30s luistervenster te openen (`LISTEN_PERM_ALLOWED`) woont uitsluitend lokaal op het ontvangende kastje zelf — een externe server mag dit recht nooit kunnen toekennen.
6. **Win32 Unicode- & Layout-Regel (Geen `*A` ANSI UI-functies):** Gebruik in `src/platform/win32/` **nooit** ANSI `*A`-wrappers (`DrawTextA`, `CreateFontA`, `MessageBoxA`, `CreateWindowExA` of `_snwprintf` met `%hs`) en vertrouw **nooit** uitsluitend op `<activeCodePage>UTF-8</activeCodePage>` in `.manifest`. Wanneer `uhura.exe` vanaf een `\\wsl.localhost\...` UNC-pad start (of in Windows' SxS Activation Context Cache zit), slaat `csrss.exe` het manifest over en valt ANSI terug op `CP1252` (`"â€”"` mojibake). Converteer UTF-8 altijd expliciet op een vaste stackbuffer met `MultiByteToWideChar(CP_UTF8, ...)` naar native UTF-16 `*W`-functies (`DrawTextW`, `CreateFontW`, `MessageBoxW`), zet `OBJECT_DEPENDS` op `.rc -> .manifest` in CMake, en houd bij `DrawTextW` rekening met het feit dat `DT_VCENTER` alléén met `DT_SINGLELINE` werkt.
7. **Volledige Fabrieksreset bij Verhuizen:** Intercoms verhuizen tussen huishoudens (bijv. tijdelijk naast het bed na een operatie). Een fabrieksreset wist **altijd de complete NVS-partitie fysiek** (`nvs_flash_erase_partition`, nooit alleen `nvs_erase_all` of losse keys), wist eerst alle geheimen in RAM (keypair, kringsleutels, sessiesleutels), verifieert daarna dat er niets terugleesbaar is, en maakt bij de volgende boot een **volledig nieuwe identiteit** aan. Geen coredump naar flash, geen Wi-Fi-gegevens buiten de eigen namespace. De reset staat achter een lokale pincode (beveiliging tegen ongelukken) en mag nooit via het netwerk zonder lokale bevestiging worden uitgevoerd.
