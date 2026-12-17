# UHURA — Robuuste Low-Latency Familie-Intercom (Embedded C23 voor ESP32, Linux & Windows 11)

**UHURA** (vernoemd naar communicatie-officier *Lt. Uhura* van de *USS Enterprise*, met interne pakket-header `'UHUR'`) is een lichtgewicht, eind-tot-eind versleuteld en razendsnel opstartend **Push-to-Talk & Welzijns-intercomsysteem** voor **ESP32-hardware** (met I2S-audio, fysieke knoppen en LEDs), **Linux** (`x86_64`, Raspberry Pi, NVIDIA Jetson) en **Windows 11** (`uhura.exe` zonder installatie of DLL's).

![UHURA Intercom conceptschets: fysiek tafelkastje met grote knoppen, status-LEDs en eenvoudige bediening thuis](./docs/uhura-intercom-concept.jpg)

<p align="center">
  <img src="./docs/uhura-win11.png" alt="UHURA Native Windows 11 Intercom Client" width="472" />
</p>

---

## Systeemoverzicht & Contextdiagram (Actoren & Netwerkpaden)

UHURA verbindt familieleden en ruimtes automatisch via een **3-traps verbindingsladder**: lokaal Wi-Fi/LAN werkt **100% Off-Grid zonder internet**, thuisrouters prikken rechtstreeks naar elkaar open (*Direct WAN Hole-Punching*), en achter strenge 4G CGNAT of bedrijfsfirewalls neemt een eigen **Zero-Knowledge Switchboard** het naadloos over als blinde relay:

![UHURA Netwerkopbouw: Local LAN, Internet Firewall Traversal, uhura-switchboard en End-to-End Encryptie](./docs/uhura-intercom.svg)

```mermaid
flowchart TB
    subgraph HuisMa["Huis Bewoner / Oudere (Thuis-Wi-Fi)"]
        MaBeneden["ESP32 Kastje Woonkamer (Noodvolume + 30s Far-Field Mic)"]
        MaBoven["ESP32 Kastje Overloop (Synchrone Hele-Huis Dekking)"]
        Schuur["Post in Schuur / Tuin (100% Off-Grid LAN)"]
    end

    subgraph Mantelzorgers["Mantelzorgers & Familie (Buitenshuis / Onderweg)"]
        Edwin["Mantelzorger Laptop (uhura.exe op Windows 11 / Linux)"]
        Zus4G["Familielid Onderweg (4G Hotspot / CGNAT)"]
    end

    subgraph CloudNL["Eigen Beheer (Dual-VPS Switchboard)"]
        SB["uhura-switchboard (Puur C23 epoll, Zero-Knowledge)"]
    end

    MaBeneden <-->|"Laag 1: Off-Grid LAN (0 ms, UDP 4710/4711)"| MaBoven
    MaBeneden <-->|"Laag 1: Off-Grid LAN (werkt zonder internet!)"| Schuur
    Edwin <-->|"Laag 2: Direct WAN Hole-Punch (P2P E2E AEAD)"| MaBeneden
    Edwin <-->|"15s Registratie (Cookie-beveiligd)"| SB
    MaBeneden <-->|"15s Registratie + NAT Keepalive"| SB
    Zus4G <-->|"Laag 3: Blinde 16B Relay over 4G CGNAT"| SB
```

---

## Waarom dit project bestaat: Eenvoud & Bruikbaarheid voor Échte Mensen

Moderne smartphones, apps en pc's doen er minuten over om op te starten, zitten vol menu's, wachtwoorden en updates, en zijn voor bijvoorbeeld ouderen of slechthorenden vaak onnodig ingewikkeld of te zacht.

UHURA lost een concreet menselijk probleem op: **direct, helder en zorgeloos stemcontact tussen kamers of huishoudens** (zoals met een ouder op leeftijd, tussen huis en werkplaats, of tussen lab en kantoor):

- **Direct aan in ~2 seconden (niet in minuten):** Stekker erin en vrijwel direct klaar om te praten vanuit het eigen geheugen — geen besturingssysteem dat eerst een minuut moet booten.
- **1 Knop = 1 Persoon, 1 Lampje = 1 Betekenis:** Grote, duidelijke fysieke knoppen en losse LEDs (via een `MCP23017` I2C GPIO-expander). Geen touchscreens of verwarrende knippercodes:
  - **Groen lampje bij een naam:** diegene is online en bereikbaar.
  - **Geel/wit lampje bij een naam:** diegene praat *nú* tegen jou (zodat je direct ziet wie er spreekt).
  - **Rood lampje ("MIC AAN"):** jouw microfoon staat open — 100% transparante privacy in één oogopslag.
  - **Knop van een persoon indrukken = direct spreken; loslaten = klaar.**
- **Luid, helder en afgestemd op minder goed gehoor:** Ontworpen voor krachtige I2S-versterkers, met vaste-komma spraakfiltering en automatische volumeregeling (AGC/limiter) zodat zowel zachte als luide stemmen altijd duidelijk en onvervormd klinken.
- **Unieke "Roep & Luister" Welzijnscheck (Hele-Huis Dekking bij Valgevaar):**
  - Telefoons liggen vaak in een andere kamer en smartwatches of noodkettingen liggen aan de lader of zijn af tijdens het douchen. Specifiek door de bewoner gemachtigde naasten (en *niemand* anders, lokaal op het kastje vergrendeld!) kunnen een **Welzijnsoproep op noodvolume** starten, waarna één of meerdere kastjes in huis (bijv. *Woonkamer* én *Overloop/Badkamer*) synchroon **30 seconden gevoelig terugluisteren** zonder dat er een knop hoeft te worden ingedrukt — zodat zelfs zacht roepen of kloppen op een deur van afstand direct wordt gehoord, met duidelijke indicatie in welke ruimte het geluid klinkt (zie [docs/DESIGN_CARE_LISTEN.md](./docs/DESIGN_CARE_LISTEN.md)).
- **Slimme "Kringen" & Overal Verbinding (van Huiskamer tot Eduroam):**
  - Elke intercom kan lid zijn van één of meerdere **Kringen** (via een simpele koppelcode). Zo kan *Jij* praten met *Ma* en *Zus*, en kan *Zus* daarnaast praten met haar *Schoonmoeder*, zonder dat *Schoonmoeder* bij jou op een knop verschijnt.
  - Werkt **100% Off-Grid op hetzelfde thuis-Wi-Fi** (bijv. tussen zolder, woonkamer en schuur als het internet eruit ligt, zelfs zonder router of NTP-klok!), werkt thuis stekker-erin over internet zonder VPN (via automatische UDP Hole Punching), én heeft een versleutelde poort-443 fallback voor strenge bedrijfs- en universiteitsnetwerken zoals **Eduroam**.

---

## Educatieve Context (Fontys ICT): Van "Code Schrijven" naar Écht Software Engineering

Dit project is daarnaast opgezet vanuit **Fontys ICT** als praktijkcasus en leerproject voor het effectief bouwen van serieuze systemen met moderne **Agentic AI-tools** (zoals *Google Gemini* en *Claude Opus*).

Het vak van de ICT'er verschuift fundamenteel: **het intypen van regels code is niet langer het knelpunt — vakmanschap in Software Engineering is belangrijker dan ooit.** Een AI-agent kan razendsnel code genereren, maar zonder sterke engineering-sturing ontstaat kwetsbare spaghetti. Dit repository laat stap voor stap zien welke menselijke vaardigheden het verschil maken:

1. **Mens- en domeingerichte analyse:** Altijd vertrekken vanuit de eindgebruiker (wat heeft iemand die slecht hoort of geen techneut is écht nodig?) en vanuit de fysieke werkelijkheid van hardware en netwerken.
2. **De juiste vragen stellen & besluiten onderbouwen:** Randgevallen vóór de bouw blootleggen — zoals *Symmetric NAT* op Eduroam, of waarom I2S-DMA niet in ESP32 PSRAM mag staan tijdens flash-schrijfacties — en keuzes vastleggen in [docs/REQUIREMENTS_AND_ROADMAP.md](./docs/REQUIREMENTS_AND_ROADMAP.md).
3. **Harde kwaliteitskaders opleggen ([AGENTS.md](./AGENTS.md)):** Eerst een goedgekeurd ontwerp ([docs/DESIGN.md](./docs/DESIGN.md)), pas daarna implementatie onder strikte embedded-regels (*NASA Power of 10* & *Zenoh-pico* eigenaarschap).
4. **Deterministisch testen voor veiligheid en betrouwbaarheid:** Door alle kernlogica 100% los te koppelen van besturingssysteem en hardware, wordt elk pakket, elk geheugenpad en elk verlies-scenario in milliseconden geautomatiseerd getest voordat het op echte hardware draait.

> Gebruik deze repo gerust als studiemateriaal: lees eerst [AGENTS.md](./AGENTS.md), bekijk daarna het ontwerp in [docs/DESIGN.md](./docs/DESIGN.md), het welzijnsoproep-ontwerp in [docs/DESIGN_CARE_LISTEN.md](./docs/DESIGN_CARE_LISTEN.md), de architectuurbesluiten in [docs/REQUIREMENTS_AND_ROADMAP.md](./docs/REQUIREMENTS_AND_ROADMAP.md) en de uitgebreide achtergrondverhalen voor **hexnut.net / Elektor** in [docs/PROJECT_LOG_BLOG_NOTES.md](./docs/PROJECT_LOG_BLOG_NOTES.md).

---

## Technische Kenmerken & Doelplatformen

Één gedeelde, platform-vrije C23-kern (`src/core/`) bedient twee werelden en compileert vanaf nul in **~2 seconden**:

| Eigenschap | Invulling |
|---|---|
| **Doelhardware (3 Targets)** | **1. ESP32 / ESP32-S3** (8 MB PSRAM, I2S mics + DAC, `MCP23017` knoppen/LEDs)<br>**2. Linux Native** (`x86_64` PC/server, `aarch64` Raspberry Pi & NVIDIA Jetson)<br>**3. Windows 11 Native** (standalone `~955 KB` `uhura.exe` zonder externe DLL's, zie [docs/DESIGN_WINDOWS_CLIENT.md](./docs/DESIGN_WINDOWS_CLIENT.md)) |
| **Audioprofiel (Wi-Fi & 4G)** | **Opus `36 kbps`** (`48 kHz` mono, `20 ms` frames = `960` samples/pakket, **`50 pkt/s`**), zelfherstellende **`80 ms` jitterbuffer** met actieve in-band **LBRR FEC** en **PLC** |
| **Beveiliging & Off-Grid LAN** | **Monocypher 4.0.2** (`X25519` + `XChaCha20-Poly1305` + `BLAKE2b` header-maskering): ~`134 B` Zero-Magic UDP-spraakpakketten + `108 B` Multi-NIC `LAN_BEACON` (poort `4710`) |
| **Geheugenmodel** | **0 dynamische allocaties (`malloc`/`free`)** — zowel `core/` als de Linux- en Windows-HAL draaien 100% op statische en stack-begrensde buffers |
| **Externe Dependencies** | **Alleen `libopus`** (plus 2 losse C-bestanden `monocypher.c/.h` direct in `src/core/crypto/` — **0 zware frameworks of OpenSSL**) |
| **Codeerstandaard** | Strikte **C23** (`-Wall -Wextra -Werror -Wpedantic -Wconversion -Wvla`), expliciet `_Owned` / `_Loaned` eigenaarschap, Strong Types, Parameter Object Pattern en **0 globale variabelen** |

---

## Pakketgroottes, Bandbreedte & 4G Dataverbruik (24/7 Standby vs. Spreken)

Is het duur om een UHURA-post **24 uur per dag online te houden via een 4G-simkaartje** (bijvoorbeeld als backup-verbinding bij een oudere thuis, in een camper of op een buitenlocatie)? **Nee — in rust verbruikt UHURA minder dan `1 kilobit per seconde` (`~165 tot 240 MB per hele maand`):**

### 1. Exacte Pakketgroottes (`'UHUR'` v2 + `20 ms` Opus @ `36 kbps`)
Mobiele 4G-providers rekenen altijd inclusief de **`28 bytes` IPv4+UDP-header** (`20 B IPv4 + 8 B UDP`) bovenop de versleutelde UDP-payload:

| Pakkettype | Interval / Tempo | UDP-payload | Totaal op de draad (incl. `28 B` IPv4+UDP) | Opbouw |
|---|---|---:|---:|---|
| **Spraak (`AUDIO`, Direct LAN/WAN)** | `50 pkt/s` *(alléén tijdens spreken)* | **~`134 B`** | **~`162 B`** | `12 B` gemaskeerde header + `16 B` inner-header + `~90 B` Opus (`20 ms`) + `16 B` Poly1305 MAC |
| **Spraak via Switchboard (`SB_RELAY`)** | `50 pkt/s` *(alléén tijdens spreken)* | **~`150 B`** | **~`178 B`** | `16 B` blinde Relay-header + `~134 B` `'UHUR'` v2 pakket |
| **Peer NAT-Heartbeat (`HEARTBEAT`)** | Elke **`5 s`** per online peer | **`44 B`** | **`72 B`** | Leeg `'UHUR'` v2 controlepakket (`12 + 16 + 0 + 16 B`) |
| **Switchboard Keepalive (`SB_REGISTER`)** | Elke **`15 s`** (Client → VPS) | **`188 B`** | **`216 B`** | `32 B` prefix + `28 B` auth/cookie + `112 B` E2E `NodeCard` + `16 B` MAC |
| **Switchboard Peer-lijst (`SB_PEER_LIST`)** | Elke **`15 s`** (VPS → Client) | **`52 B + N×118 B`** | **`80 B + N×118 B`** | Voor een kring van 3 posten (`N = 2` andere peers): `288 B` UDP / **`316 B`** totaal |
| **Off-Grid `LAN_BEACON` *(alleen lokaal)*** | Elke **`5 s`** op lokaal Wi-Fi/LAN | **`108 B`** | **`136 B`** | Blijft strikt op het eigen thuisnetwerk (`UDP 4710`, gaat **nooit** over 4G/WAN) |

### 2. Rekenvoorbeeld 4G-Dataverbruik (Kring van 3 posten continu online)
- **24/7 Standby (niemand praat — microfoons 100% gesloten):**
  - Switchboard registratie + antwoord elke `15 s`: `(216 + 316) B / 15 s` = **`35,5 bytes/s`**
  - Peer NAT-heartbeats elke `5 s` (2 peers uit + 0..2 peers in): `144 .. 288 B / 5 s` = **`28,8 .. 57,6 bytes/s`**
  - **Totaal in rust:** **`~64 tot 93 bytes/s` (`0,5 – 0,75 kbit/s`)** → **`~0,33 MB per uur`** → **`~5,5 tot 8,0 MB per dag`** → slechts **`~165 tot 240 MB per maand`** bij 24/7 continu gebruik! *(Een goedkoop IoT- of prepaid-simkaartje van 500 MB/maand is dus al ruim voldoende).*
- **Tijdens actief spreken (`50 pakketjes/s`):**
  - `50 pkt/s × ~162 B` (Direct) tot `~178 B` (Relay) = **`~8,1 tot 8,9 KB/s` (`~65 – 71 kbit/s`)**.
  - **1 minuut spreken (of 2× 30s welzijns-luisteren)** kost slechts **`~0,50 MB`** (`500 KB`).

---

## Snel Bouwen & Testen op Linux (Pixi + CMake)

Dit project gebruikt [Pixi](https://pixi.sh) zodat de volledige C23-toolchain (`cmake`, `ninja`, `c-compiler`, `libopus`, `alsa-lib`) op zowel `linux-64` (`x86_64`) als `linux-aarch64` (Raspberry Pi / Jetson) met één commando identiek werkt:

```bash
# Configureer, compileer (server + client + strikte -Werror) en draai alle 11 unit-tests:
pixi run test

# Cross-compileer vanuit Linux/WSL een losse standalone Windows 11 executable (./build-win/uhura.exe):
pixi run build-win
```

Hierna staan drie kant-en-klare binaries klaar:
- `./build/uhura` — Linux Intercom client (ALSA + Off-Grid LAN + WAN Switchboard).
- `./build/uhura-switchboard` — Pure C23 `epoll` Switchboard-server voor de Amsterdamse VPS'en (linkt **uitsluitend `libc.so.6`**, `0` extra pakketten nodig op Ubuntu/Debian!).
- `./build-win/uhura.exe` — Standalone Windows 11 GUI-intercom zonder losse `.dll`'s (zie [docs/HANDLEIDING_VOOR_ZUS.md](./docs/HANDLEIDING_VOOR_ZUS.md) en [uhura.txt.example](./uhura.txt.example)).

---

## Zero-Config Gebruik op het Lokale Netwerk (Linux & Windows 11)

Dankzij **Off-Grid Multi-NIC LAN Discovery (`UDP 4710`)** en **`'UHUR'` v2 Encryptie (`UDP 4711`)** zijn er **geen IP-adressen of handmatige post-ID's** meer nodig:

1. **Op Windows 11:** Dubbelklik op `uhura.exe` (zelfs zonder `uhura.txt` start hij direct in `kring = thuis`, maakt eenmalig `uhura_node.key` aan en toont jouw permanente **`Mijn Code: XXXX-XXXX-XXXX-XXXX`** met een **`[Kopieer Code]`** knop).
2. **Op Linux (`x86_64` of Raspberry Pi / Jetson):**
   ```bash
   ./build/uhura --name "Linux-Zolder"
   ```
   *(Meerdere kringen? Voeg `--kring <naam>` toe; testen zonder geluidskaart kan met `--no-audio`.)*

> **Tip voor Ubuntu 24.04 Desktop met PipeWire:**  
> Omdat Pixi een geïsoleerde `alsa-lib` gebruikt, kun je op een desktop met PipeWire óf een direct hardware-device kiezen (`--capture-dev plughw:0,0`), óf Ubuntu's PipeWire-pluginpad meegeven:  
> `ALSA_PLUGIN_DIR=/usr/lib/$(uname -m)-linux-gnu/alsa-lib ./build/uhura --name "Linux-Zolder"`

### Gebruik Buitenshuis via Eigen Switchboard VPS (`uhura-switchboard`)

Voor verbinding tussen verschillende huishoudens of over 4G kun je `uhura-switchboard` op één of twee kleine Linux-VPS'en draaien (zie [`deploy/`](./deploy)):

1. **Op de VPS (Ubuntu/Debian — zet `4711/udp` en evt. `443/udp` open in je firewall):**
   ```bash
   sudo /usr/local/bin/uhura-switchboard \
     --config /etc/uhura/allowed_kringen.conf \
     --port 4711 --alt-port 443 \
     --status-json /run/uhura/status.json
   ```
   Controleer live registraties en statistieken op elk moment met `cat /run/uhura/status.json`.
2. **Op Windows 11 (`uhura.txt` naast `uhura.exe`) en Linux (`--server`):**
   - Voeg in `uhura.txt` toe: `server = jouwdomein.nl:4711` (of geef op Linux `--server jouwdomein.nl:4711` mee).
   - Zodra de cookie-handshake slaagt, verschijnt direct **`SB:OK`** (Linux CLI) of **`SB: Verbonden`** (Windows GUI), en toont elke peer rechts zijn actieve route (`LAN`, `Direct` of `Relay`).
   - **Let op bij testen op de VPS zelf:** unicast UDP-poort `4711` wordt exclusief vergrendeld tegen poortkaping (`EADDRINUSE` / self-loop guard). Draai je een `uhura`-client op **dezelfde machine** als `uhura-switchboard`, geef de client dan een eigen lokale poort mee (`--port 4712`).

### Praktijkscenario Testen: "Roep & 30s Luisteren" met Cryptografische `NodeCode`

1. Klik in `uhura.exe` op **`[Kopieer Code]`** (of lees `Mijn NodeCode` af bij het opstarten op Linux, bijv. `A7F3-91C0-4B2E-1108`).
2. **Start het kastje van Moeder** met laag avondvolume (`10%`) en geef alléén de `NodeCode` van vertrouwde kinderen luistertoestemming:
   ```bash
   ./build/uhura --name "Ma-Woonkamer" --volume 10 --allow-listen A7F3-91C0-4B2E-1108
   ```
   *(Of zet op Windows `allow_listen = A7F3-91C0-4B2E-1108` in `uhura.txt`.)*
3. Binnen `< 1 seconde` vinden beide posten elkaar automatisch op het Wi-Fi/LAN en wordt elk spraakpakket eind-tot-eind versleuteld (`XChaCha20-Poly1305` + `BLAKE2b` header-maskering, zonder herkenbare `'UHUR'` header op Wireshark).
4. Druk bij de mantelzorger op **`WELZIJNS-OPROEP`** (of `w` op Linux): het volume bij Moeder springt naar **`100% (NOOD!)`**, en na loslaten opent via de eenmalige `ChallengeNonce` gedurende maximaal **30 seconden** het `+24 dB` *Far-Field* luistervenster.

### Interactieve Toetsen in de Terminal
| Toets | Actie |
|---|---|
| `Spatie` of `t` | **Normale PTT Aan / Uit** (gewone oproep op het ingestelde kamer-volume) |
| `w` | **Welzijnsoproep ("Roep & 30s Luisteren")** — roept op **100% noodvolume** en opent na loslaten gedurende 30s het gevoelige luistervenster (alleen indien door ontvanger toegestaan met `--allow-listen <ID>`) |
| `x` | **Sluit 30s luistervenster direct** (werkt zowel bij de beller als lokaal bij de bewoner) |
| `-` / `+` | Verlaag / verhoog het lokale speaker-volume (`0% .. 100%`) |
| `Enter` | Direct PTT loslaten |
| `1` .. `9` | Zet post `1..9` aan/uit in de doel-selectie (meerdere kamers tegelijk mogelijk) |
| `a` | **All-Call** (selecteer alle geconfigureerde posten tegelijk) |
| `c` | Wis doel-selectie |
| `q` | Netjes afsluiten |

---

## Projectstructuur

```text
.
├── AGENTS.md                        # Strikte embedded C-regels & Design-First werkwijze
├── cmake/
│   └── mingw-w64-x86_64.cmake       # Toolchain voor statische Windows 11 cross-compile
├── deploy/
│   ├── allowed_kringen.conf.example # Voorbeeld Zero-Knowledge Kring-tokens voor VPS
│   └── uhura-switchboard.service    # Geharde systemd-service voor Ubuntu/Debian VPS
├── docs/
│   ├── DESIGN.md                    # Systeem-, 'UHUR'-protocol- & type-ontwerp (Fase 1)
│   ├── DESIGN_CARE_LISTEN.md        # Ontwerp & beveiliging 30s "Roep & Luister" welzijnscheck
│   ├── DESIGN_WINDOWS_CLIENT.md     # Architectuur standalone Windows 11 client (uhura.exe)
│   ├── DESIGN_SECURITY_AND_DISCOVERY.md # 'UHUR' v2 Zero-Magic crypto, DoS-trechter & Kringen
│   ├── DESIGN_ESP32_BRINGUP.md      # Multi-Board ESP32 architectuur & 4-staps bring-up plan
│   ├── HANDLEIDING_VOOR_ZUS.md      # Korte niet-technische gebruikersgids voor Windows
│   ├── REQUIREMENTS_AND_ROADMAP.md  # Architectuurbesluiten, Kringen, Android & ESP32-plan
│   └── PROJECT_LOG_BLOG_NOTES.md    # Verhaallijnen & ontwerpafwegingen (hexnut.net / Elektor)
├── firmware/
│   └── esp32/                       # ESP-IDF v6.1 Multi-Board project (Louder-ESP32 H9 + eigen PCB)
├── pixi.toml                        # Multi-arch, MinGW-w64 & ESP-IDF build/flash taken
├── CMakeLists.txt                   # Strikte C23 build & CTest configuratie (Server & Clients)
├── uhura.txt.example                # Voorbeeld dubbelklik-configuratie naast uhura.exe
├── include/
│   ├── core/                        # 100% OS-vrije headers, Strong Types, _Owned & _Loaned
│   └── platform/                    # Smalle Linux, Win32 & Multi-Board ESP32 HAL-interfaces
├── src/
│   ├── core/                        # Pure protocol-, Switchboard-, crypto-, DSP- & Opus-kern
│   │   └── crypto/                  # Monocypher 4.0.2 (X25519, XChaCha20-Poly1305, BLAKE2b)
│   └── platform/
│       ├── esp32/                   # Multi-board ESP32 HAL (boards/, VDD_ADC, SRAM/PSRAM)
│       ├── linux/                   # Linux Multi-NIC LAN, WAN Switchboard, ALSA & CLI
│       ├── linux_server/            # Pure C23 epoll Switchboard-server (uhura-switchboard)
│       └── win32/                   # Windows 11 Multi-NIC LAN, WAN Switchboard, WinMM & GUI
└── tests/                           # 11 deterministische unit-testsuites (Linux én Windows)
```

---

## Stapsgewijze Roadmap

Zie [docs/REQUIREMENTS_AND_ROADMAP.md](./docs/REQUIREMENTS_AND_ROADMAP.md) voor de volledige onderbouwing per fase:

- [x] **Fase 1 — Pure C23 Kern, "Roep & 30s Luisteren" & Linux Intercom:** Zero-`malloc` Opus `48 kHz` / `20 ms` (`50 pkt/s`, `36 kbps` met LBRR FEC), zelfherstellende `80 ms` jitterbuffer, `'UHUR'` protocol met `ChallengeNonce`, Far-Field AGC + noodvolume-override en Linux ALSA/UDP app.
- [x] **Fase 2a — Native Windows 11 Client (`uhura.exe`):** Losse standalone Windows GUI-executable (`~955 KB` incl. `libopus` + *Monocypher*, `0` externe DLL's, high-res waitable timer, on-demand microfoonopening) met `[Kopieer Code]` knop en live `LAN`/`Direct`/`Relay` + `SB: Verbonden` indicatie.
- [x] **Fase 4 — `'UHUR'` v2 Zero-Magic Crypto, `NodeId`, Off-Grid LAN Discovery & DoS-Trechter:** Per-datagram `XChaCha20-Poly1305` + QUIC-stijl `BLAKE2b` header-maskering (~`134 B` UDP-spraakpakketten, 100% packet-loss bestendig), 64-bit anti-replay met NTP-loze `BootSessionSalt` en Multi-NIC `108 B` `LAN_BEACON` op UDP `4710`.
- [x] **Fase 5 — Dual-VPS Switchboard (`uhura-switchboard`), WAN Hole-Punching & Blinde Relay:** Pure C23 `epoll` server voor Ubuntu/Debian (`libc.so.6`-only, Zero-Knowledge `SbAuthTokenHex`, stateless cookie anti-amplificatie, `SIGHUP` hot-reload, `/run/uhura/status.json`) + automatische 3-traps client-padkeuze (*LAN → Direct WAN Hole-Punch → Relay*) en Dual-VPS failover (`11/11` unit-tests groen).
- [ ] **Fase 2b — Multi-Board ESP32 Hardware Bring-up *(In uitvoering — zie [DESIGN_ESP32_BRINGUP.md](./docs/DESIGN_ESP32_BRINGUP.md))*:** Stap B1 (8 MB PSRAM/SRAM-bewijs, `VDD_ADC` USB-C bewaking en real-time `20 ms` Fixed-Point Opus + AEAD op `3,48 ms` RX / `11,96 ms` TX) bewezen op **Sonocotta Louder-ESP32 H9**; volgende stap is Stap B2 (`TAS5805M` I²C/I²S chime) → Stap B3/B4 (Wi-Fi live intercom).
- [ ] **Fase 2c — Native Android Client (`uhura.apk` via NDK C23 + `AAudio`):** Slanke ~1,5 MB Android-app op exact dezelfde `src/core/` (standaard 0%-batterij oproep-modus + optionele Foreground-Service standby voor aan de lader, zonder Firebase).
- [ ] **Fase 3 — 3-Slots Wi-Fi, Captive Portal (ESP32), Django Dashboard & TCP-443 Eduroam Tunnel:** Webbeheer bovenop `/run/uhura/status.json` & `allowed_kringen.conf`, plus Nginx/Caddy `/tunnel` fallback.
- [ ] **Fase 6 — Acoustic Echo Cancellation (AEC):** Handsfree full-duplex optie achter de reeds voorbereide `20 ms` DSP-poort.
