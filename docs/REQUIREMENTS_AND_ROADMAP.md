# Masterplan, Architectuurbesluiten & Stapsgewijze Roadmap (`UHURA`)

Dit document legt de systeemeisen, ontwerpbeslissingen (met onderbouwing) en het stapsgewijze bouw- en testplan vast voor het volledige **UHURA Intercomsysteem** over **drie target-platformen**:
1. **Linux Native** (`x86_64` & `aarch64` — PC, server, Raspberry Pi, NVIDIA Jetson)
2. **ESP32 Embedded** (8 MB PSRAM, I2S microfoons + Audio DAC en `MCP23017` fysieke knoppen/LEDs)
3. **Windows 11 Native** (`uhura.exe` — één kleine standalone `.exe` op WASAPI + Winsock2 + Win32 paneel/systray, zie [DESIGN_WINDOWS_CLIENT.md](./DESIGN_WINDOWS_CLIENT.md))

en over meerdere netwerkomgevingen (LAN, thuis-internet én **Eduroam**/CGNAT).

Net als in [Shared_Energy_Telemetry_Device](https://github.com/edwin-oetelaar/Shared_Energy_Telemetry_Device) geldt één vaste regel voor de fasering: **elke stap eindigt met een werkend en testbaar systeem**, en vóór elke stap keuren we eerst het deelontwerp goed conform [AGENTS.md](../AGENTS.md).

---

## 1. Kernvisie & Doelgroep-eisen

Het einddoel op hardware is géén ingewikkelde computer of smartphone-app, maar een **compact, robuust fysiek intercomkastje** dat ook voor ouderen of minder goed horenden volstrekt vanzelfsprekend werkt:

1. **Direct aan in seconden (< 2,5 s), niet in minuten:** Stroom erop = binnen een kwart seconde branden de statuslampjes en binnen ~2 seconden is Wi-Fi verbonden en kan er gesproken worden vanuit de lokale peer-cache.
2. **Luid, helder en verstaanbaar geluid:** Voldoende akoestisch vermogen (I2S DAC/versterker), automatische volumeregeling (AGC/limiter zodat zachte en luide sprekers even duidelijk binnenkomen), filtering voor spraakverstaanbaarheid, en géén inschakel-plop.
3. **Eén Knop = Eén Persoon, Eén Lampje = Eén Betekenis:** Grote fysieke knoppen en losse LEDs via een **I2C GPIO-expander (`MCP23017`)**. Geen menu's, geen touchscreens, geen onbegrijpelijke knippercodes. **Knipperen (langzaam pulseren) heeft precies één betekenis: iemand zocht contact en wacht op antwoord** (zie `DESIGN_MESSAGES.md`):
   - **Groen bij naam:** Deze persoon is bereikbaar (online).
   - **Geel/Wit bij naam:** Deze persoon praat nú tegen jou.
   - **Paars pulserend bij naam:** Deze persoon zocht contact en wacht op antwoord (verdwijnt zodra je terugpraat, of met "alles gezien").
   - **Rood centraal ("MIC AAN"):** Jouw microfoon staat nu open (100% duidelijke privacy-indicatie).
   - **Systeemlampje:** Verbinding met netwerk is in orde.
4. **Licht & Simpel blijven:** De hele kern compileert op een pc in ~2 seconden, gebruikt nul dynamische geheugenallocatie (`malloc`/`free`), en blijft vrij van zware frameworks.

---

## 2. Hergebruik uit Bestaande Eigen Projecten

We hoeven het wiel niet opnieuw uit te vinden; twee eerdere eigen projecten leveren direct bewezen kennis en C-bouwstenen voor de ESP32- en netwerklaag:

| Bronproject | Wat daar al bewezen is | Hoe we het in `UHURA` benutten |
|---|---|---|
| **[microlink](https://github.com/chat-l18l/microlink)** | ESP32 Tailscale/DERP/WireGuard stack op SRAM + 8 MB PSRAM: `x25519`, `chacha20poly1305`, `blake2s`, `ml_stun.c` (NAT discovery), `ml_peer_nvs.c` (NVS peer-cache), en `ml_derp.c` (TLS relay over TCP `443` door 4G CGNAT heen), zonder gedeelde mutexen tussen FreeRTOS-taken. | Levert de exacte lichtgewicht C-cryptoprimitieven, NVS peer-opslag, STUN hole-punching logica én het bewezen patroon om via TCP/TLS `443` dwars door **Eduroam** en CGNAT te komen. |
| **[Shared_Energy_Telemetry_Device](https://github.com/edwin-oetelaar/Shared_Energy_Telemetry_Device)** | **3-slots Wi-Fi selectie** met éénmalige 2s scan (`wifi_slots.c`, `wifi_storage.c`), **Captive Portal** (`dns_server.c`, `wifi_provisioning.c`, `wifi_web.c`, `uri_decode.c`), host unit-tests op Linux, en scherpe beveiligingsafwegingen (`BESLUIT-c5-h5.md`). | Maakt eenmalige Wi-Fi + Kring-setup bij bijv. je moeder thuis eenvoudig via een telefoon, terwijl het kastje tegelijkertijd jouw eigen werkbank-Wi-Fi én hotspot in de andere 2 slots onthoudt. |

---

## 3. Vastgelegde Architectuurbesluiten (ADR's)

### Besluit 1 — Één Platform-loze C-Core voor zowel Linux als ESP32
- **Keuze:** Alle protocol-, codec-, jitterbuffer-, mixer-, AGC- en pakket-cryptologica leeft in `src/core/` zonder één enkele Linux- of ESP-IDF-header. Linux heeft `src/platform/linux/`; ESP32 krijgt `src/platform/esp32/`.
- **Onderbouwing:** Een bug of randgeval in netwerk-roaming, jitter of audio-mixing testen en reproduceren we in **2 seconden** op Linux met `pixi run test`, in plaats van telkens firmware te flashen en met twee fysieke bordjes te gokken.

### Besluit 2 — Geheugenindeling op ESP32: PSRAM (4 MB gemapt) vs. Interne SRAM
- **Context:** Het doel-board heeft **8 MB PSRAM**, waarvan **4 MB direct in de memory-map** hangt.
- **Keuze:**
  - Grote, niet-ISR contexten zoals `IntercomCore_Owned` (~290 KB voor Opus encoder + 4 gelijktijdige Opus decoders + jitterbuffers) worden statisch in het gemapte **PSRAM-segment** (`EXT_RAM_BSS_ATTR`) geplaatst — wij hoeven de audio- of meerspreker-capaciteit op de ESP32 dus **niet** te verarmen!
  - **I2S DMA-buffers, `SpscPcmRing_Owned` en GPIO/I2C-interruptdata blijven verplicht in interne SRAM** (`.dram0.bss`).
- **Onderbouwing:** Wanneer ESP-IDF naar NVS-flash schrijft (bijv. om een gewijzigd peer-IP of Wi-Fi slot te bewaren), wordt de SPI-bus/cache naar externe flash én PSRAM kort gepauzeerd. Als I2S-DMA of een interrupt op dat moment PSRAM aanraakt, stottert de audio of treedt een cache-error panic op. Met DMA + SPSC-ring in interne SRAM loopt de real-time 10 ms audioklok 100% ongestoord door.

### Besluit 3 — Eigen Slank Switchboard vs. Volledige Tailscale Control-Plane (Opstarttijd!)
- **Afweging:** We zouden `microlink` compleet tegen Tailscale/Headscale kunnen aanhangen, óf we gebruiken een eigen slank UHURA-Switchboard (Django) met alleen de kleine C-bouwstenen uit `microlink` (`x25519` + `chacha20poly1305` + STUN + NVS-cache + simpele poort-443 relay).
- **Keuze:** **Eigen slank UHURA-protocol + Offline-first NVS-cache** (optioneel kan op Linux natuurlijk nog steeds over een bestaande WireGuard/Tailscale-interface gepraat worden).
- **Onderbouwing:**
  1. **Opstarten in ~2 seconden:** Een volledige Tailscale Noise + HTTP/2 + 512 KB JSON map-synchronisatie kost bij koude start al gauw 5 tot 10 seconden en leunt op Tailscale's control-plane. Met onze gecachte NVS-peers (`ml_peer_nvs`) is het kastje zodra Wi-Fi een IP heeft (~1,5–2 s) **meteen live**; verversing bij het Switchboard gebeurt rustig op de achtergrond.
  2. **Nul configuratie voor familie:** Je hoeft geen Tailscale-accounts of ACL-bestanden te beheren voor *Ma / Zus / Schoonmoeder*; één korte Kring-code in het webportaal volstaat.

### Besluit 4 — Asymmetrische "Kringen" & Scheiding `NodeId` vs. Fysieke Knop
- **Context:** *Jij* praat met *Ma* en *Zus*; *Zus* praat met *Jij*, *Ma* én *Schoonmoeder*, zonder dat *Schoonmoeder* bij jou op een knop komt.
- **Keuze:**
  1. Elk kastje kan lid zijn van **meerdere Kringen** (groepscodes) en ziet uitsluitend de leden uit zijn eigen kringen.
  2. Elk kastje genereert bij zijn allereerste boot éénmalig een eigen `X25519` sleutelpaar in NVS/disk; een **64-bit `NodeId`** (fingerprint van de publieke sleutel) identificeert het kastje op het netwerk.
  3. Elk kastje beheert **lokaal** zijn eigen knoppentoewijzing (`Knop 1 -> NodeId Ma`, `Knop 2 -> NodeId Zus`) zodat knoppen nooit spontaan van volgorde wisselen.

### Besluit 5 — De 4-Traps "Eduroam-Proof" Verbindingsladder, Zero-Magic Stealth & DoS-Trechter
- **Context:** Thuis bij Ma & Zus werkt directe UDP Hole Punching zonder VPN uitstekend, maar op **Eduroam** blokkeren *Symmetric Enterprise NAT* en DPI-firewalls herkenbare VPN/UDP-protocollen (zelfs standaard WireGuard `04 00 00 00` en Tailscale `"TS💬"` hebben vaste byte-signatures). Daarnaast mag een stroom valse pakketten een ESP32 of VPS nooit qua CPU uitputten.
- **Keuze (volledig uitgewerkt in [DESIGN_SECURITY_AND_DISCOVERY.md](./DESIGN_SECURITY_AND_DISCOVERY.md)):**
  1. **Per-Datagram AEAD + QUIC-stijl *Header Protection* via Monocypher (0 externe libraries!):** Elk `'UHUR'` v2 pakket (~84 bytes op de draad, tegenover ~60 bytes in v1) wordt zelfstandig versleuteld en geauthenticeerd met `ChaCha20-Poly1305` + `BLAKE2b` header-maskering (2 losse C-bestanden van *Monocypher*, ~15 KB, `0` `malloc`). Hierdoor staat er **géén enkele vaste herkenbare byte** meer op de draad en veroorzaakt zelfs zwaar pakketverlies of reordering **nooit** synchronisatieverlies.
  2. **Goedkoopste-Check-Eerst DoS-Trechter:** Lengte → lokaal slot → 64-bit anti-replay bitmap → 400-cycle `Poly1305` MAC worden gecontroleerd **vóór** `libopus` of de jitterbuffer ooit één byte te zien krijgt.
  3. **Dual-VPS Switchboard in Amsterdam + 4-Traps Padkeuze:** Met twee eigen Linux VPS'en in Amsterdam als primaire + backup Switchboard kiest elke peer automatisch: (1) Direct LAN (`0 ms`) → (2) Direct WAN UDP Hole Punching (`0 ms`) → (3) Blinde UDP-443 Relay → (4) Uitgaande TCP/TLS-443 Relay ("Eduroam-modus", gebruikmakend van reeds ingebouwde OS/ESP-IDF TLS zonder OpenSSL-bloat).

### Besluit 6 — Bediening via `MCP23017` (I2C + Interrupt) & Directe Persoonsknoppen
- **Keuze:**
  - Op het ouderen-/huiskamerkastje werkt elke grote naamknop als **directe Push-to-Talk naar die persoon** (indrukken **[EDWIN]** = selecteer Edwin + spreek; loslaten = klaar). Op een uitgebreid paneel blijft meervoudige selectie + groepsomroep eveneens beschikbaar.
  - De `MCP23017` wordt aangesloten met zijn `INTA`/`INTB` hardware-interruptlijn op één ESP32 GPIO, zodat de I2C-bus in rust stil is (geen digitale stoorpulsen bij de audio-printbanen) en direct bij een knopdruk wordt uitgelezen.

### Besluit 7 — Audio-keten Afgestemd op Slechthorenden & "Roep & Luister" Val-check (Pure Core DSP)
- **Keuze:** Voeg in `src/core/` een vaste-komma (integer, 0 `malloc`) spraakkonditionering én een strikt geautoriseerde **30-seconden "Roep & Luister" welzijnsmodus** toe (volledig uitgewerkt in [DESIGN_CARE_LISTEN.md](./DESIGN_CARE_LISTEN.md)):
  1. **150 Hz 2e-orde High-Pass Filter** (verwijdert kast-dreun en plofklanken, spaart versterkervermogen voor het spraakgebied).
  2. **Spraak-AGC + Soft Limiter + Far-Field Boost (+24 dB tijdens 30s welzijns-luisteren):** Tilt zachte sprekers — en tijdens een welzijnscheck zelfs zacht roepen of kloppen op een deur op 6 meter afstand (met `OPUS_SIGNAL_AUTO` zodat geklop niet als ruis wordt weggefilterd!) — op naar een duidelijk verstaanbaar niveau zonder clipping.
  3. **Strikte lokale per-peer luistertoestemming (`LISTEN_PERM_ALLOWED`), Nood-Volume Override & Multi-Kamer Dekking:** Alleen specifiek op het kastje van de bewoner zelf goedgekeurde personen (bijv. zoon en dochter, nooit andere kring-leden) kunnen via een replay-veilige `ChallengeNonce` een Welzijnsoproep doen op **100% noodvolume** gevolgd door een eenmalig **30s Far-Field luistervenster** (altijd met hoorbare toon en rood **MIC AAN**-lampje). Meerdere kastjes in één huis (bijv. *Woonkamer* + *Overloop/Badkamer*) kunnen hierbij synchroon roepen én tegelijk terugluisteren zonder rondzingen, met indicatie uit welke ruimte geluid klinkt.
  4. **Hardware Mute-sturing** voor de I2S DAC/versterker bij opstarten en rust (geen ruis of inschakel-knal in een stille slaapkamer/woonkamer).

### Besluit 8 — Veilig Wi-Fi Captive Portal met 3 Netwerk-slots
- **Keuze:** Neem het 3-slots scan-ontwerp uit `Shared_Energy_Telemetry_Device` over (zodat *Thuis Werkbank*, *Huis Moeder* en *Telefoon-Hotspot* naast elkaar bewaard blijven zonder trage 20-minuten verbindingslussen).
- **Beveiliging (les C5 uit `BESLUIT-c5-h5.md`):** Het configuratie-AP gaat **niet** ongevraagd openstaan als de router van de bewoner even herstart, maar **uitsluitend** wanneer alle 3 slots leeg zijn (gloednieuw kastje) óf wanneer iemand bewust een fysieke Setup-knopcombinatie indrukt, beveiligd met een uniek WPA2-setupwachtwoord per apparaat.

### Besluit 9 — Derde Target: Kleine Standalone Windows 11 `.exe` (MinGW-w64 / Clang C23, Geen Stack-Bloat)
- **Keuze:** Ondersteun een native Windows 11 client (`src/platform/win32/` op basis van WASAPI low-latency audio, Winsock2 en een compact Win32 knoppenvenster + System Tray, zie [DESIGN_WINDOWS_CLIENT.md](./DESIGN_WINDOWS_CLIENT.md)).
- **Compiler & Packaging:** Gebruik **MinGW-w64 GCC** (cross-compile vanuit Linux/WSL in ~2 seconden) of **LLVM/Clang** op Windows in plaats van Microsofts `cl.exe`, zodat volledige C23 en `<stdatomic.h>` ondersteund blijven en `libopus` statisch meegelinkt wordt tot **één losse `uhura.exe` (< 500 KB)** zonder losse DLL's of installers.
- **Cross-platform Geheugenregel:** Omdat een Windows `.exe` standaard slechts 1 MB stack heeft (en een ESP32-taak 8–16 KB, tegenover 8 MB op Linux), plaatsen alle platform-entrypoints de grote top-level context (`AppRuntime_Owned` / `IntercomCore_Owned`) in statische opslag of een opstart-arena en nooit op een kleine functie-stack.

### Besluit 10 — 100% Off-Grid LAN-Werking Zónder Internet, Server of NTP-Klok
- **Context:** Als thuis de internetverbinding eruit ligt (of op een erf/boot/camper met enkel een lokaal Wi-Fi netwerk tussen bijv. *Zolder*, *Woonkamer* en *Schuur*), mogen de intercoms niet afhankelijk zijn van het externe Switchboard of van een internet-tijdserver (NTP).
- **Keuze (volledig gespecificeerd in [DESIGN_SECURITY_AND_DISCOVERY.md](./DESIGN_SECURITY_AND_DISCOVERY.md) §5):**
  1. **Versleuteld 108-byte `LAN_BEACON` elke 5s op Subnet-Broadcast + Multicast (`239.255.85.72:4710`):** Uit de lokale `kring`-naam (standaard `"thuis"`) wordt met `BLAKE2b` direct een 32-byte groepssleutel afgeleid waarmee posten op hetzelfde Wi-Fi elkaars `NodeId`, naam en `X25519` publieke sleutel zonder server leren kennen, gevolgd door directe Unicast audio.
  2. **Zero-Wall-Clock & AutoIP (`169.254.x.x`):** Geen enkele controle gebruikt kalendertijd (zodat een koude herstart op `1970-01-01` na stroomuitval nooit faalt; anti-replay reset via een random `BootSessionSalt`), en met `LWIP_AUTOIP` werkt het zelfs op een kaal Wi-Fi punt zonder DHCP-router.

### Besluit 11 — Zero-Knowledge C23 `epoll` Switchboard met Stateless Cookie Anti-Amplificatie & Losgekoppeld Django-Beheer
- **Keuze:**
  1. **Puur C23 `uhura-switchboard` op native Linux `epoll` + `timerfd` + `signalfd` (`0` externe libraries, alléén `libc.so.6`):** Geen `libuv`/`libev`, geen OpenSSL en geen runtime database-afhankelijkheid; herstarten of updaten van een latere Django web-app verbreekt **nooit** een actief gesprek (koppeling verloopt via `allowed_kringen.conf` + `SIGHUP` en atomaire `/run/uhura/status.json` in RAM).
  2. **Strikte Sleutelscheiding (*Need-to-Know*) & Anti-Amplificatie:** De VPS ontvangt alléén `SwitchboardAuthKey` (`token = label:<64-hex>`) en kent `KringKey` **niet**, waardoor de server geen kamernamen kan lezen en geen `X25519`-sleutels kan vervalsen. Een stateless `16-byte` `BLAKE2b` IP:Poort-cookie (`68 B` challenge op een `188 B` registratie = `0,36x`) sluit zowel UDP-amplificatie als endpoint-kaping door gespoofte bron-IP's wiskundig uit.

### Besluit 12 — Vierde Target: Slanke Native Android App (`uhura.apk`) Zónder Firebase
- **Context:** Familieleden hebben niet altijd hun laptop openstaan, maar wél hun Android-telefoon bij de hand.
- **Keuze:** Hergebruik `src/core/` voor **100% ongewijzigd** via de Android NDK (Clang C23 + native `<aaudio/AAudio.h>` 10 ms audio) met een flinterdunne Kotlin UI (~1,5 MB `.apk`, sideloadbaar zonder Play Store of Google Firebase). Standaard gebruikt de app `0%` batterij wanneer gesloten, met een expliciete schakelaar *"Blijf bereikbaar op achtergrond (aan de lader)"* via een eigen Android Foreground Service.

---

## 4. Stapsgewijze Roadmap (Bouw & Test per Fase)

Elke fase heeft een heldere afbakening, een eigen kort detail-ontwerp vooraf, en een concrete praktijktest voordat we naar de volgende fase gaan:

### Fase 1 — Pure C23 Kern, "Roep & 30s Luisteren" & Linux Intercom *(Voltooid ✅)*
- **Opgeleverd:** Platform-vrije `src/core/` (Opus `48 kHz` `20 ms` / `50 pkt/s` @ `36 kbps` met LBRR FEC, `'UHUR'` protocol met `ChallengeNonce`, lokale meervoudige mantelzorger-autorisatie `allow_listen` met 1-op-1 retour-exclusiviteit, Far-Field AGC + 150 Hz High-Pass + Nood-Volume Override, zelfherstellende `80 ms` Wi-Fi/4G jitterbuffer met FEC/PLC & burst-recovery, PTT + 30s `DuplexGate`), Linux ALSA/UDP app en deterministische CTest unit-testsuites. Bouwtijd: ~2 seconden.

### Fase 2a — Native Windows 11 Client (`uhura.exe`) *(Voltooid ✅)*
- **Opgeleverd:** Losse standalone Windows 11 GUI-executable (`build-win/uhura.exe`, ~955 KB incl. statische `libopus` + *Monocypher*, `0` externe DLL's, on-demand microfoonopening tegen AV false-positives, gecross-compiled via `pixi run build-win`), met dubbelgebufferd Win32 knoppen- en LED-paneel, `[Kopieer Code]` knop en gebruikershandleiding ([HANDLEIDING_VOOR_ZUS.md](./HANDLEIDING_VOOR_ZUS.md)). Alle 11 `.exe` unit-testsuites draaien en slagen native op Windows 11.

### Fase 4 — `'UHUR'` v2: `NodeId`, Zero-Magic Crypto, DoS-Trechter & Off-Grid LAN Discovery *(Voltooid ✅ op Core, Linux & Win11)*
- **Opgeleverd:**
  - *Monocypher 4.0.2* (`src/core/crypto/monocypher.c/.h`, `0` `malloc`): `X25519` sessiesleutels, per-datagram `XChaCha20-Poly1305` (`44..300 B`, ~84 B spraak), QUIC-stijl `BLAKE2b` header-maskering (geen `'UHUR'` magic op Wireshark) en een 64-bit `ReplayWindow_Owned` met NTP-vrije `BootSessionSalt` reset na stroomuitval.
  - Dynamische `NodeId -> Slot (1..16)` koppeling + cryptografische `allow_listen` op `"XXXX-XXXX-XXXX-XXXX"` `NodeCode` (werkt ongeacht ontdekkingsvolgorde op verschillende kastjes).
  - Multi-NIC `108 B` `LAN_BEACON` discovery op UDP poort `4710` (`SIOCGIFCONF` op Linux, `GetIpAddrTable` op Windows 11, directe Unicast-Echo reply `< 100 ms`) + persistente `uhura_node.key` opslag via `getrandom()` / `BCryptGenRandom()`.
  - Volledig bewezen in `test_crypto_beacon` en `test_wire_crypto` (`9/9` suites groen in `0,04 s`).

### Fase 2b — Multi-Board ESP32 Hardware Bring-up (`Louder-ESP32 H9` → Eigen Board) *(In uitvoering: Stap B1 ✅ op hardware, Stap B2 volgende — zie [DESIGN_ESP32_BRINGUP.md](./DESIGN_ESP32_BRINGUP.md))*
- **Onderdelen & Voortgang:**
  - **Multi-Board ESP-IDF v6.1 opzet *(Voltooid ✅)*:** Zelfstandig `firmware/esp32/` project + modulaire **Multi-Board profielen** (`boards/louder_esp32_h9.defaults` + `board_louder_esp32_h9.c` actief, en `board_uhura_custom_proto.c` klaar voor het latere definitieve intercomboard), waarbij `src/core/` zonder kopieerwerk 1-op-1 meecompileert (`423 KB` `.bin`).
  - **Stapsgewijze Bring-up (`Stap B1 t/m B4`):**
    1. **Stap B1 — Boot, PSRAM/SRAM & Core Benchmark *(Voltooid & bewezen op Louder-ESP32 H9 `COM8` ✅)*:** Bevestigde `ESP32-D0WD-V3 (v3.1)` met `8 MB` QIO Flash + `8 MB` Quad PSRAM @ `80 MHz`, `SpscPcmRing_Owned` in interne SRAM (`0x3ffbb510`, `203 KB` DMA-SRAM vrij), `IntercomCore_Owned` in gemapte PSRAM (`0x3f800000`, `3,38 MB` PSRAM vrij), `VDD_ADC` = `4,95 V` (USB-C `25%` volumecap), en real-time `20 ms` Fixed-Point Opus + Monocypher cyclus op **`3,48 ms` RX (`17,3%`)** en **`11,96 ms` TX (`59,7%`)** met zero VLA's en zero `malloc`.
    2. **Stap B2 — `I2C` Scan + TI `TAS5805M` Sound Chip *(Volgende stap bij hervatten!)*:** Gedeelde `I2cBus_Owned` (`GPIO21`/`27`) met adres-scanner, strikte `I2S0` klok-vóór-`PDN#` (`GPIO33`) opstartsequentie, automatische USB-C volumebegrenzing en pop-vrije UHURA-chime / `440 Hz` testtoon via `SW4` (`GPIO0`) en UART.
    3. **Stap B3 — Knoppen & Audio-Capture:** Onboard `SW4` (`GPIO0`) + optionele `MCP23017` op gedeelde I²C-bus, en zowel synthetische TX-testtoon (voor onbestukte mic-header) als live 24-bit `I2S` MEMS-capture (`GPIO13`).
    4. **Stap B4 — Volledige Intercom op Wi-Fi:** NVS `NodeKeypair_Owned` opslag (met NVS-schrijftest tijdens lopende audio!), Off-Grid `LAN_BEACON` (`4710`) en versleutelde `'UHUR'` v2 spraak + Switchboard tussen **Louder-ESP32**, **Windows 11 (`uhura.exe`)** en **Linux (`uhura`)**.

### Fase 3 — 3-Slots Wi-Fi & Veilig Captive Portal op ESP32
- **Doel:** Het ESP32-kastje kan zonder hercompileren van jouw werkbank naar het huis van je moeder verhuizen.
- **Onderdelen:**
  - Integratie van het 3-slots Wi-Fi scan-model en Captive Portal (gebaseerd op `Shared_Energy_Telemetry_Device`, geschreven volgens onze strikte ownership- en strong-type regels + Linux unit-tests voor de pure slot/form-logica).
  - Setup-modus te activeren via knopcombinatie op de `MCP23017`, met duidelijke LED-indicatie ("Instelmodus actief").
- **Oplevertest Fase 3:** Verbinden via telefoon met het Captive Portal, Wi-Fi + hotspot instellen, en verifiëren dat het kastje na stroomonderbreking binnen ~2 seconden weer online is.

### Fase 5 — Dual-VPS Switchboard (`uhura-switchboard`), WAN Hole-Punching & Blinde Relay *(Voltooid ✅)*
- **Opgeleverd:**
  - `switchboard_proto.c`, `switchboard_engine.c`, `switchboard_client.c` en `main_switchboard.c` (`uhura-switchboard` linkt uitsluitend `libc.so.6`, `0` `malloc`, `SIGHUP` hot-reload, atomaire `status.json` en `deploy/uhura-switchboard.service`).
  - Automatische 3-traps client-padkeuze (*Direct LAN → Direct WAN Hole-Punch → Blinde `16 B` Relay*), Dual-VPS failover, exclusieve unicast UDP-poortbescherming (`0` `SO_REUSEADDR` / `SO_EXCLUSIVEADDRUSE` + `SB_CLI_ERR_SELF_ENDPOINT` self-loop guard) en live `SB:OK` / `SB: Verbonden` uplink-status in zowel Linux als Windows 11 (`11/11` unit-tests groen).
  - *Optionele vervolgstap:* Django web-dashboard bovenop `status.json`/`allowed_kringen.conf` + Caddy/Nginx `/tunnel` TCP-443 wrapper voor netwerken waar UDP volledig geblokkeerd is.

### Fase 2c — Native Android Client (`uhura.apk` op NDK C23 + `AAudio`)
- **Doel:** Dezelfde `src/core/` (inclusief Off-Grid LAN + Amsterdam Switchboard + 30s Care-Listen) beschikbaar maken op de Android-telefoon van familieleden (~1,5 MB `.apk`, 0% batterij in rust + optionele Foreground-Service lader-standby, zonder Firebase).

### Fase 6 — Acoustic Echo Cancellation (AEC) & Handsfree Optie
- **Doel:** Optionele handsfree terugpraat-modus achter de bestaande `DuplexGate_process_10ms` aansluiting (op Linux via lichte fixed-point AEC, op ESP32-S3 eventueel ondersteund door ESP-SR / hardware-acceleratie).
