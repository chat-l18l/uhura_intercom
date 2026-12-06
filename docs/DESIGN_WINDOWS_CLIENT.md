# Ontwerp & Implementatie: Native Windows 11 Client (`uhura.exe`)

**Status:** Geïmplementeerd & Native Geverifieerd op Windows 11 (`pixi run build-win`)  
**Resultaat:** Eén losse, direct startende **native Windows 11 executable (`build-win/uhura.exe`, ~955 KB incl. statische `libopus` + *Monocypher* 4.0.2)** zonder installer, zonder externe `.dll`-bestanden en zonder web/Java/.NET-frameworks, gebouwd bovenop exact dezelfde `src/core/` als Linux en ESP32.

---

## 1. Waarom een Native Windows Client Waardevol is (Twee Redenen)

1. **Voor de mantelzorgers overdag (*Edwin* én *Zus*):**
   - Bij Moeder thuis staat straks het fysieke **ESP32-kastje** met echte knoppen in de woonkamer en op de overloop.
   - Maar de familieleden zitten overdag vaak achter een **Windows 11 laptop of pc**. Door simpelweg één mapje met `uhura.exe` en een tekstbestandje `uhura.txt` te delen (zie [HANDLEIDING_VOOR_ZUS.md](./HANDLEIDING_VOOR_ZUS.md)), dubbelklikt je zus op `uhura.exe` en heeft ze zonder enige installatie direct een virtueel intercomkastje op haar scherm.
2. **Praktisch ontwikkelvoordeel op een Windows 11 PC met WSL2:**
   - WSL2 draait onder Windows 11 achter een virtuele NAT-switch en een vertraagde audio-brug (>100 ms vertraging). Een native `uhura.exe` draait **rechtstreeks op Windows 11 zelf**: direct bereikbaar op het LAN-IP van de pc én met echte low-latency `10 ms` audioblokken op de Windows geluidskaart — ideaal als tegenstation tijdens het testen van het ESP32-prototype en met mensen op andere locaties.

---

## 2. De Cross-Compile Architectuur (`pixi run build-win`)

### Waarom `MinGW-w64` GCC (UCRT) vanuit Pixi in plaats van Microsoft `cl.exe`?
Microsofts traditionele `cl.exe` (MSVC) ondersteunt moderne **ISO C23** (`[[nodiscard]]`, `<stdatomic.h>`) nog altijd onvolledig. Door in `pixi.toml` het officiële `conda-forge` pakket `gcc_win-64` (GCC 15/16 UCRT cross-compiler) op te nemen:
- Bouw je vanuit elke Linux- of WSL-terminal zonder `sudo apt` met één commando (`pixi run build-win`) de volledige Windows-versie.
- Compileert [CMakeLists.txt](../CMakeLists.txt) via `FetchContent` automatisch `libopus` statisch mee (`-static`), zodat `uhura.exe` **nul losse `.dll`-bestanden** nodig heeft en uitsluitend standaard Windows 11 systeem-DLL's aanspreekt (`USER32.dll`, `GDI32.dll`, `WINMM.dll`, `WS2_32.dll`, `IPHLPAPI.DLL`, `bcrypt.dll` en Windows UCRT).
- Draaien alle **11 deterministische unit-testsuites** óók 1-op-1 als native Windows `.exe`-bestanden.

---

## 3. Opbouw van `src/platform/win32/` (`0` `malloc`, `0` globals)

```text
┌──────────────────────────────────────────────────────────────────────────────┐
│                       src/platform/win32/ (Dunne Win32 HAL)                  │
│                                                                              │
│  ┌──────────────────────┐  ┌────────────────────┐  ┌──────────────────────┐  │
│  │ audio_winmm.c        │  │ net_winsock.c      │  │ main_win32.c         │  │
│  │ Event-Driven 4x10ms  │  │ Winsock2 non-block │  │ Dubbelgebufferd GDI  │  │
│  │ 48kHz Mono S16 boven │  │ UDP (InetPtonA,    │  │ knoppenvenster +     │  │
│  │ Windows WASAPI mixer │  │ 0 heap allocaties) │  │ uhura.txt auto-config│  │
│  └──────┬──────────▲────┘  └──────┬────────▲────┘  └──────────┬───────────┘  │
└─────────┼──────────┼──────────────┼────────┼──────────────────┼──────────────┘
          │          │              │        │                  │
          ▼          │              ▼        │                  ▼
┌──────────────────────────────────────────────────────────────────────────────┐
│          Ongewijzigde src/core/ (gedeeld met Linux & ESP32!)                 │
└──────────────────────────────────────────────────────────────────────────────┘
```

1. **Audio (`src/platform/win32/audio_winmm.c` — On-Demand Microfoon & Speaker Prefill):**
   - Gebruikt vijf statisch voorbereide `WAVEHDR`-blokken van exact `960` samples (`20 ms` @ `48 kHz` mono `int16_t`) met `CALLBACK_EVENT` en een `2-frame` (`40 ms`) SPSC speaker-prefill + drift-cap tegen fase-underruns.
   - **Cruciale privacy- & antivirus-eigenschap:** bij het opstarten opent `uhura.exe` alléén de luidspreker; de fysieke Windows-microfoon (`waveInOpen`) blijft bij rust **100% gesloten** en gaat pas *on-demand* open wanneer de gebruiker op Spreken drukt of een geautoriseerd 30s-luistervenster actief is. Dit voorkomt zowel onterechte Windows Defender AI-spywaremeldingen bij het opstarten als een permanent brandend microfoon-icoontje in de Windows 11-taakbalk.
2. **Windows 11 Manifest, Versie-informatie & Native UTF-16 Tekstrendering (`uhura.rc`, `uhura.manifest`, `main_win32.c`):**
   - Ingebakken via `windres` met `asInvoker` UAC-rechten, Windows 10/11 compatibiliteits-GUID, `PerMonitorV2` DPI-scherpte, `<activeCodePage>UTF-8</activeCodePage>` en `VS_VERSION_INFO` metadata.
   - Alle teksten en foutmeldingen gebruiken daarnaast expliciet `MultiByteToWideChar(CP_UTF8)` + `DrawTextW` / `CreateFontW` / `MessageBoxW`, zodat UTF-8 leestekens (`—`) en namen óók foutloos renderen wanneer `uhura.exe` vanaf een netwerkpad (`\\wsl.localhost\...`) wordt gestart waar `csrss.exe` SxS-manifests overslaat.
3. **Sleutelopslag & Netwerk (`identity_win32.c` + `net_winsock.c`):**
   - Persistente 32-byte sleutelseed (`uhura_node.key` naast `uhura.exe`) gevoed door `BCryptGenRandom`.
   - Zero-`malloc` Multi-NIC Off-Grid LAN Discovery op UDP poort `4710` via `GetIpAddrTable()` (`SO_REUSEADDR` zodat meerdere lokale testposten bakens kunnen delen) + non-blocking Winsock2 `'UHUR'` v2 audio & Switchboard op poort `4711` met **`SO_EXCLUSIVEADDRUSE`** + self-loop guard (zodat een tweede proces nooit stilzwijgend de unicast poort kan kapen).
4. **GUI, High-Resolution Klok, `[Kopieer Code]` & Zero-Config Opstart (`src/platform/win32/main_win32.c`):**
   - Geen globale variabelen (`WinAppRuntime_Owned*` hangt aan het venster via `GWLP_USERDATA`), en exacte `20,00 ms` klok-tracking via `CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)` + `WSAEventSelect(..., FD_READ)` in `MsgWaitForMultipleObjects` (`< 0,5 ms` timer-jitter en `< 0,1 ms` Wi-Fi pakket-ontvangst, 100% single-threaded zonder mutexen).
   - Start direct **zónder `uhura.txt`** op in `kring = thuis` met de Windows-computernaam, toont bovenaan de permanente **`Mijn Code: XXXX-XXXX-XXXX-XXXX`** met een **`[Kopieer Code]`** klembordknop, toont live de Switchboard-uplink (`SB: Verbonden` / `SB: Verbinden...`) plus per peer het gekozen pad (`LAN`, `Direct`, `Relay`), en ondersteunt optioneel `uhura.txt` (`name = ...`, `kring = ...`, `server = ...`, `allow_listen = XXXX-XXXX-XXXX-XXXX`).
   - **Echte vasthoud-knoppen met de muis (`SetCapture` op `WM_LBUTTONDOWN` / `WM_LBUTTONUP`):** Knop ingedrukt houden = spreken, loslaten = luisteren (of bij de oranje Welzijns-knop: automatisch 30 seconden gevoelig meeluisteren).
5. **Berichten (fase 1b, zie `DESIGN_MESSAGES.md` §5.1b):**
   - **Geheugen:** gedeelde core-`MessageService` in één `VirtualAlloc`-arena bij het opstarten, gewist bij afsluiten.
   - **In het venster:** paars pulserende postenrij en een berichtenblok (▶ / "Houd: terug" / [×] / "Alles gezien", `M` / `Shift+M`).
   - **Melding:** een **eigen** niet-activerend meldingsvenster rechtsonder, plus een knipperende taakbalk. Op Windows 11 bleek de systeemvakballon onzichtbaar, hoewel `Shell_NotifyIconW` "ok" gaf.
   - **Privacy:** de microfoon blijft dicht tijdens het afspelen.
