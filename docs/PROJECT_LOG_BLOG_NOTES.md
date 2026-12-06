# Engineering Log & Achtergrondverhalen (`hexnut.net` / *Elektor*)

Dit document bundelt de inhoudelijke verhaallijnen, praktijkscenario's, ontwerpafwegingen en het werkproces achter **UHURA**, bedoeld als rijke broncontext voor artikelen op **hexnut.net**, **Elektor Magazine** en onderwijsmateriaal bij **Fontys ICT**.

De focus ligt bewust **niet** op losse code-commits, maar op *welke menselijke en fysische problemen we tegenkomen*, *welke ontwerpfouten op de loer liggen*, en *hoe we die met doordachte systeemarchitectuur oplossen*.

---

## Aflevering / Thema 1: Waarom een "Dom" Kastje Slimmer is dan een Smartphone

### Het menselijke vertrekpunt
Wie voor een ouder op leeftijd of slechthorende familielid een communicatie-oplossing zoekt, merkt al snel dat consumentenelektronica de verkeerde kant op is geoptimaliseerd:
- Smartphones, tablets en pc's vragen om updates, ontgrendelcodes, touchscreens en menu's, en doen er een minuut over om op te starten.
- Het volume van een telefoon op luidsprekerstand is vaak te zacht of te schel voor iemand met ouderdomsslechthorendheid (*presbyacusis*).
- Bestaande intercoms werken óf alleen binnen één huis (DECT/analoog), óf dwingen iedereen in één centrale cloud-app van een fabrikant.

### De ontwerpfilosofie ("Star Trek Enterprise" aan de muur)
In *Star Trek* opent niemand een app om met de machinekamer te praten: je drukt op één fysieke knop aan de muur, roept *"Brug aan Machinekamer"*, en laat los. Vandaar de projectnaam **UHURA** (en de 4-byte protocol-magic `'UHUR'`).

Vertaald naar echte elektronica en software leverde dat vier harde producteisen op:
1. **Koude start binnen ~2 seconden:** Een ESP32 met 8 MB PSRAM en I2S-audio start direct op vanuit zijn lokale flash-cache, zonder eerst op een zware cloud-synchronisatie te hoeven wachten.
2. **1 Knop = 1 Persoon, 1 Lampje = 1 Betekenis:** Uitgevoerd met een eenvoudige `MCP23017` I2C GPIO-expander. Geen knipperpatronen die je uit het hoofd moet leren: groen is bereikbaar, geel/wit betekent *deze persoon spreekt nú*, en één felrood lampje betekent *jouw microfoon staat open*.
3. **Asymmetrische "Kringen" in plaats van één groepschat:** In het echte leven wil *Jij* kunnen praten met *Moeder* en *Zus*, en wil *Zus* óók kunnen praten met haar *Schoonmoeder* — zonder dat die schoonmoeder automatisch bij jou in de woonkamer op een knop verschijnt. Door één kastje lid te laten zijn van meerdere onafhankelijke *Kringen* (elk met een simpele koppelcode) ontstaat een natuurlijk sociaal netwerk zonder ingewikkeld beheer.
4. **Van huiskamer tot Eduroam:** Thuis prikt het kastje via *UDP Hole Punching* rechtstreeks door de router heen (0 ms omweg), maar in een afgeschermd universitair lab op **Eduroam** (waar *Symmetric NAT* en UDP-blokkades gelden) schakelt het automatisch terug naar een eind-tot-eind versleutelde tunnel over poort `443`.

---

## Aflevering / Thema 2: Het Val-Scenario — "Roep & 30 Seconden Luisteren"

### Het probleem waar draagbare techniek faalt
Ouderen die alleen wonen zijn vaak bang om te vallen en dan niemand te kunnen bereiken:
- De mobiele telefoon of vaste hoorn ligt op tafel in de woonkamer terwijl je in de gang uitglijdt.
- Een **smartwatch** met valdetectie ligt 's nachts op het nachtkastje aan de lader, en gaat juist vóór het douchen in de badkamer (de gevaarlijkste plek met natte tegels!) af.
- Zelfs een traditionele alarmketting om de hals wordt in bed of onder de douche vaak afgedaan, of iemand raakt versuft en drukt niet op de knop.

Het idee kwam rechtstreeks van moeders zelf: *"Kun jij vanuit jouw huis niet gewoon door de intercom roepen 'Ma, is alles goed daar?' — en dat het kastje mij dan 30 seconden kan horen zónder dat ik naar de knop hoef te kruipen? Al lig ik achter de deur van de gang, dan kan ik nog roepen of met mijn vuist tegen de deur slaan zodat jij weet dat je moet komen."*

### De technische en ethische puzzel: Veiligheid zónder Afluister-risico
Een microfoon die van buitenaf geactiveerd kan worden raakt direct aan privacy en veiligheid. Als je dat slordig ontwerpt, bouw je onbedoeld een afluisterapparaat. Daarom hebben we dit op **systeem- en protocolniveau** dichtgetimmerd met vijf bewuste ontwerpafwegingen:

1. **Waarom een keiharde limiet van 30 seconden in de firmware?**
   - We hebben bewust besloten om **géén commando "zet microfoon open tot nader order"** in het `'UHUR'`-protocol op te nemen. Als een netwerkverbinding wegvalt tijdens een gesprek, zou een microfoon anders urenlang open kunnen blijven staan.
   - In plaats daarvan telt een begrensde toestandsmachine (`DUPLEX_STATE_AUTO_REPLY_TX`) in de pure C-kern exact `3000 ticks × 10 ms = 30,0 seconden` af, bewaakt met compile-time en runtime assertions. Na 30 seconden klapt de microfoon **altijd** fysiek dicht met een hoorbare sluittoon. Wil de mantelzorger nog iets vragen of geruststellen (*"Ik heb je gehoord, ik stap nu in de auto!"*), dan roept hij opnieuw in.
2. **Lokale toestemming op het kastje van Moeder (niet in de cloud!):**
   - Moeder kan prima een praatje maken met de buurvrouw of kennissen via de intercom, maar die krijgen standaard `LISTEN_PERM_DENIED`.
   - Uitsluitend de cryptografische identiteit van specifiek door haar aangewezen personen (alleen zoon en dochter, bevestigd met een fysieke knopdruk op háár kastje) krijgt lokaal `LISTEN_PERM_ALLOWED`. Zelfs als de centrale adresboek-server ooit gehackt zou worden, kan die server niemand luisterrechten geven.
3. **Protocol-uitbreiding tegen Replay-Aanvallen (`ChallengeNonce`):**
   - Wat als iemand op het lokale Wi-Fi of internet vandaag een geldig "Welzijnsoproep"-pakket van de zoon onderschept en dat pakket morgen opnieuw naar Moeders kastje stuurt?
   - Daarom opent `PACKET_KIND_CARE_CALL_START` de microfoon **niet** direct. Zodra de zoon uitgesproken is, stuurt Moeders kastje eerst een eenmalig willekeurig 64-bit getal (`PACKET_KIND_LISTEN_CHALLENGE`). Pas wanneer het kastje van de zoon binnen 2 seconden live bewijst dat hij die specifieke uitdaging kent (`PACKET_KIND_LISTEN_CONFIRM`), gaat het 30-seconden venster open — en wordt de audio uitsluitend naar die éne beller teruggestuurd. Een oud pakket herhalen wordt direct geweigerd.
4. **Nood-Volume Override & Geen Stille Modus:**
   - Staat het volume bij Moeder 's avonds op 10% of op stil, dan drukt een geautoriseerde Welzijnsoproep dat tijdelijk door naar **100% noodvolume**, zodat de oproep door het hele huis klinkt (en zet het volume na afloop netjes terug).
   - Er bestaat géén "stille afluisterstand": het kastje speelt altijd eerst een duidelijke aankondigingstoon en zet het felrode **MIC AAN**-lampje aan. Eén tik op een knop bij Moeder breekt het luistervenster bovendien direct af.

---

## Aflevering / Thema 3: Drie Verborgen Akoestische Valkuilen (en hun Oplossing)

Bij het doorrekenen van het scenario *"iemand ligt 6 meter verderop achter een deur en klopt tegen het hout"* kwamen drie prachtige audio-engineering details naar boven:

1. **Waarom standaard VoIP-codecs geklop op een deur uitwissen!**
   - Spraakcodecs (ook `libopus` wanneer die op `OPUS_SIGNAL_VOICE` staat, en al helemaal moderne AI noise-suppression op telefoons) zijn getraind om **niet-stemgeluiden weg te filteren als stoorgeluid**. Een doffe bonk op een badkamerdeur of geschuifel op de gang wordt door een telefoon vaak vakkundig weggepoetst!
   - **Oplossing:** Zodra UHURA het 30-seconden luistervenster opent, schakelt de encoder dynamisch over van `OPUS_SIGNAL_VOICE` naar `OPUS_AUTO` zonder ruisonderdrukking, gekoppeld aan een vaste-komma **Far-Field AGC (+24 dB)** met een zachte limiter. Zo wordt een zachte klop op 6 meter afstand 16× versterkt zonder dat een harde klap dichtbij pijnlijk clipt.
2. **De 120 ms Voor-Toon truc (geen echo van je eigen pieptoon):**
   - Als je op Moeders speaker een *"Microfoon gaat nu open"*-toon afspeelt op exact hetzelfde moment dat haar `+24 dB` microfoon opengaat, brult die pieptoon vol in haar eigen gevoelige microfoon terug naar de beller.
   - Daarom houdt `DuplexGate` in de eerste `12 ticks` (`120 ms`) van het luistervenster de microfoon nog dicht terwijl de aankondigingstoon speelt, dempt op `tick 13` de speaker naar 0%, en zet dán pas de `+24 dB` microfoon 30 seconden open. Omdat speaker en microfoon elkaar nooit overlappen, kan het systeem zelfs bij maximale versterking **nooit rondzingen** — zonder dat er zware Echo Cancellation nodig is!
3. **Hele-Huis Dekking met Meerdere Kastjes & het *Noise-Floor Plafond*:**
   - Omdat de kern van UHURA tot 4 gelijktijdige inkomende audiostreams kan decoderen en mixen, kun je bij een oudere twee of drie kastjes plaatsen (bijv. *Woonkamer* beneden + *Overloop* boven bij slaapkamer en badkamer). Bij één Welzijnsoproep roepen ze synchroon door het hele huis en luisteren ze daarna allebei 30 seconden terug.
   - **De valkuil:** Ligt iemand boven op de overloop en is de woonkamer beneden doodstil, dan zou een naïeve +24 dB AGC in de lege woonkamer de eigen achtergrondruis 16× opblazen en over het hulpgeroep van boven heen leggen.
   - **De oplossing:** Een *Noise-Floor Gain Cap* in onze vaste-komma DSP begrenst de versterking in een doodstille ruimte op maximaal `+6 dB`, en laat de volle `+24 dB` pas los zodra een signaal boven de stiltevloer uitkomt. Bonus: op het kastje van de mantelzorger licht direct de indicator `(GELUID!)` op bij *Boven* — zodat je onderweg erheen al weet op welke verdieping iemand ligt.

---

## Aflevering / Thema 4: Software Engineering in het Tijdperk van Agentic AI

Hoe bouw je een embedded C23 audiosysteem met dit niveau van betrouwbaarheid in uren in plaats van maanden met behulp van AI-agents (*Google Gemini* / *Claude Opus*)?

Niet door "vibe coding" (*"bouw een intercom voor me"*), maar door **strenger te engineeren dan ooit**:

1. **Regels vóór Code (`AGENTS.md`):** Voor er één `.c`-bestand bestond, zijn 7 keiharde embedded-regels vastgelegd (*NASA Power of 10* + *Zenoh-pico* eigenaarschap): nul `malloc`/`free` (zelfs `libopus` draait op statische buffers), strikt onderscheid tussen `_Owned` en `_Loaned` geheugen, geen *naked* primitieve types (`int`, `uint8_t*`) maar Strong Types (`StationId`, `ChallengeNonce`, `VolumePercent`), nul globale variabelen, en 100% scheiding tussen pure logica (`src/core/`) en hardware (`src/platform/`).
2. **Eerst Ontwerp & Kritisch Doorvragen (`docs/DESIGN*.md`):** Elke nieuwe functie (zoals het 30s luistervenster of de ESP32 PSRAM-verdeling waarbij I2S-DMA in interne SRAM móét blijven om haperen tijdens flash-writes te voorkomen) wordt eerst als ontwerpdocument uitgewerkt, besproken en goedgekeurd.
3. **Bewijs door Deterministische Simulatie (`pixi run test` in 0,03 seconde):** Omdat `src/core/` geen enkele socket of geluidskaart aanraakt, bootst `tests/test_care_listen.c` volledige huishoudens na (*Edwin*, *Zus*, *Ma-Beneden op 0% nachtstand*, *Ma-Boven met zacht geklop*, en een *ongeautoriseerde Buurman*), inclusief een onderschept netwerkpakket dat opnieuw wordt afgespeeld (*Replay Attack*). Elke wijziging compileert in minder dan 2 seconden onder `-Wall -Wextra -Werror -Wconversion` en bewijst wiskundig dat alle veiligheidsregels houden.

---

## Aflevering / Thema 5: Een Native Windows 11 Intercom van 800 KB — Zónder Electron, .NET of DLL-Hell

### Waarom een Windows `.exe` naast Linux en ESP32?
Bij Moeder in de woonkamer en op de overloop komt straks het fysieke **ESP32-kastje** met echte drukknoppen en LEDs. Maar waar zitten haar zoon en haar dochter overdag tijdens het werk of thuis? Vaak gewoon achter een **Windows 11 pc of laptop**.

Als zij vanaf hun bureau direct bereikbaar willen zijn (of even een Welzijnsoproep willen doen), wil je je zus niet vragen om Linux, Python, Java of een 250 MB zware Electron/WebView-applicatie te installeren. Je wilt een mapje met **één enkel klein bestandje `uhura.exe`** + een tekstbestandje `uhura.txt` kunnen opsturen: uitpakken, dubbelklikken en binnen `0,05 seconde` staat het "virtuele intercomkastje" klaar op haar scherm.

### Het bewijs van een schone Hardware-Abstractielaag (HAL)
Hier betaalde onze strikte scheiding uit Aflevering 4 zich op spectaculaire wijze terug:
- Aan de volledige `src/core/` (Opus-codec, `'UHUR'`-protocol, `ChallengeNonce` beveiliging, Far-Field AGC, jitterbuffers en mixer) hoefde **letterlijk nul regels code** te worden aangepast voor Windows.
- Door in `pixi.toml` de MinGW-w64 UCRT C23 cross-compiler (`gcc_win-64`) op te nemen, rolt er vanuit dezelfde Linux/WSL-omgeving met één commando (`pixi run build-win`) een volledig statisch gelinkte `uhura.exe` (~800 KB inclusief `libopus` met SSE/AVX2 optimalisaties!) uit.
- **Nul externe `.dll`-bestanden:** een inspectie met `objdump` laat zien dat `uhura.exe` uitsluitend standaard Windows systeem-DLL's gebruikt (`USER32`, `GDI32`, `WINMM`, `WS2_32` en `UCRT`), die op elke Windows 10/11 pc al in `C:\Windows\System32` staan.
- Zelfs alle 7 unit-testsuites compileerden in één keer naar `.exe` en slaagden direct native op Windows 11.

### Drie praktische details die het voor familie afmaken
1. **Echte vasthoud-knoppen met de muis:** In een terminal is "ingedrukt houden" lastig, maar in een puur Win32 GDI-venster (`WM_LBUTTONDOWN` + `WM_LBUTTONUP`) werkt de muis exact zoals de fysieke drukknop op het ESP32-kastje: muisknop ingedrukt houden = spreken (rode balk licht op), loslaten = luisteren.
2. **Dubbelklik-configuratie (`uhura.txt`):** Geen gedoe met snelkoppelingen of command-line parameters voor familieleden; `uhura.exe` zoekt naast zichzelf naar `uhura.txt` voor naam, poort en bekende posten.
3. **Meerdere gemachtigde mantelzorgers (`allow_listen = 1, 4`) met 1-op-1 privacy:** Op het kastje van Moeder kunnen zowel *broer* (`#1`) als *zus* (`#4`) op de toestemmingslijst staan om in geval van zorg het 30-seconden luistervenster te activeren (terwijl een buurman of kennis dat recht niet heeft). Daarbij bewaakt de kern een subtiele maar belangrijke privacyregel: zodra *zus* een Welzijnsoproep doet, stuurt Moeders kastje die 30 seconden audio **uitsluitend naar zus** — en nooit tegelijk ongevraagd naar broer of anderen.

---

## Aflevering / Thema 6: Waarom Windows Defender je Eigen C-Programma in Quarantaine Zet (en de Oplossing)

Iedere ontwikkelaar die een kleine, snelle C- of C++-tool voor Windows compileert loopt er vroeg of laat tegenaan: je kopieert je kersverse `uhura.exe` naar het Bureaublad, dubbelklikt — en **pats**, Windows Defender slikt het bestand in als "trojan/malware" (`!ml`). Hoe voorkom je dat, zonder dat een familielid haar virusscanner hoeft uit te zetten en zonder voor honderden euro's in bureaucratie te verzanden?

### Stap 1: Begrijpen *waarom* Defender aansloeg (Statisch vs. Gedrag)
Een losse command-line scan van het bestand met Microsofts eigen scanner (`MpCmdRun.exe -Scan -ScanType 3`) gaf verrassend genoeg **`found no threats`**. Het bestand bevatte dus geen verdachte bytes op schijf, maar werd bij het **opstarten** gepakt door de **AI-gedragsmonitor (`!ml` = Machine Learning)**.

Waarom? Onze allereerste build combineerde onbedoeld precies drie kenmerken van klassieke afluister-spyware:
1. Een niet-ondertekende MinGW `.exe` met **volledig lege PE-metadata** (geen uitgever, geen productnaam, geen versienummer).
2. **Geen Windows 10/11 Applicatie-Manifest** (waardoor Windows het proces in oudere compatibiliteits-modus draait en strenger wantrouwt).
3. **Het programma opende op milliseconde 0 bij het opstarten direct op de achtergrond de microfoon (`waveInOpen`) én een UDP-netwerkpoort**, nog vóór de gebruiker één knop had aangeraakt!

### Stap 2: De Oplossing in de Code Zelf (Gratis & Direct Effectief!)
Twee gerichte ingrepen in `src/platform/win32/` losten de quarantaine direct op:
1. **On-Demand Microfoon (`audio_winmm.c`):** Bij het opstarten opent `uhura.exe` alléén nog de luidspreker. De fysieke Windows-microfoon blijft **100% gesloten** tot het moment dat de gebruiker daadwerkelijk met de muis op *Spreken* klikt (of een geautoriseerd 30s-venster ingaat), en sluit direct weer bij loslaten. Bonus voor het vertrouwen van de eindgebruiker: ook het officiële microfoon-icoontje rechtsonder in de Windows 11-taakbalk gaat nu pas aan als onze rode balk brandt!
2. **Officieel Windows 11 Manifest & `VS_VERSION_INFO` (`uhura.rc` + `uhura.manifest`):** Meegelinkt via `windres`, met expliciete `requestedExecutionLevel="asInvoker"`, Windows 10/11 OS-compatibiliteits-GUID, `PerMonitorV2` DPI-instelling en ingevulde `CompanyName` / `ProductName`.

Na deze twee aanpassingen liet Windows Defender de `.exe` bij opstarten direct met rust.

### Stap 3: Praktische Werkwijze voor Ontwikkelaars & Uitrol (Eerlijk Overzicht)

Hoe ga je als zelfstandige embedded/C-ontwikkelaar om met Windows Defender en Code Signing?

1. **Op je eigen ontwikkel-PC (10 seconden werk, 0 afhankelijkheid):**
   - Zet tijdens het ontwikkelen één specifieke testmap op de uitsluitingslijst van Defender zodat tussentijdse builds nooit vertraagd of geblokkeerd worden (in een Admin-PowerShell: `Add-MpPreference -ExclusionPath "C:\UhuraTest"`).
2. **Een stabiele versie naar familie sturen (€0, zonder certificaat-gedoe):**
   - Sinds juni 2023 mogen certificaatuitgevers geen simpele `.pfx`-bestandjes meer verkopen; commerciële certificaten vereisen een fysieke FIPS USB-token of cloud-HSM van honderden euro's.
   - Ook "gratis" open-source signing is minder simpel dan het klinkt: wie naar `signpath.io` gaat komt op de zakelijke verkooppagina (*"Book a Demo"*), en zelfs de aparte non-profit tak (**`signpath.org`**, *SignPath Foundation*) vereist een openbare release-historie, handmatige commissie-keuring, verplichte opbouw vanuit GitHub Actions (je kunt dus *niet* op je eigen pc signeren!) en zet *"SignPath Foundation"* als uitgever op je app.
   - **Wat wél simpel en gratis werkt voor kleine verspreiding:** mocht een nieuwe release ooit toch een valse `!ml`-melding geven, dien die `.exe` dan éénmalig in via Microsofts gratis ontwikkelaarsportaal (*Microsoft Security Intelligence File Submission* → kies *Software developer*). Binnen enkele uren staat de SHA-256 hash wereldwijd op de witte lijst van Windows Defender. De ontvanger krijgt dan hooguit bij de allereerste keer het standaard blauwe Windows SmartScreen-schermpje (*"Meer informatie" → "Toch uitvoeren"*), zonder dat er ooit iets aan de virusscanner veranderd hoeft te worden.

---

## Aflevering / Thema 7: Onzichtbare 84-Byte Beveiliging — Bestand tegen Packet Loss, DPI-Firewalls én DoS (Zonder OpenSSL!)

Wanneer de intercom buiten het thuisnetwerk over het open internet (en door strenge universiteitsnetwerken zoals **Eduroam**) gaat praten, duiken drie klassieke netwerkvragen op:
1. *Kunnen firewalls ons verkeer makkelijk blokkeren op basis van de vaste `'UHUR'`-header?*
2. *Kan een aanvaller onze 240 MHz ESP32 of server platleggen met nagemaakte pakketjes die de Opus-decoder overbelasten?*
3. *Raakt de versleuteling niet uit de pas (desynchronisatie) zodra er op Wi-Fi UDP-pakketjes wegvallen?*

### Waarom zelfs WireGuard en Tailscale door firewalls worden herkend
Standaard WireGuard zet vooraan élk datapakket de vaste 4 bytes `04 00 00 00`, en Tailscale's hole-punch protocol (*DISCO*) begint elk pakket zelfs met de 6 vaste bytes `"TS💬"`. Moderne *Deep Packet Inspection (DPI)* firewalls blokkeren dat met één filterregel.

### De oplossing in `'UHUR'` v2 (met nul zware libraries!)
In plaats van een kolossale bibliotheek als OpenSSL mee te slepen, voegen we straks slechts **twee losse C-bestandjes van Monocypher (~15 KB, `0` `malloc`)** toe aan `src/core/`:
- **Geen desync bij Packet Loss (Per-Datagram AEAD):** Elk los UDP-pakketje (~60 bytes in v1 → ~84 bytes in v2) draagt zijn eigen versleutelings-IV en `16-byte Poly1305` authenticatie-tag bij zich. Al vallen er 500 pakketten op rij weg op slecht Wi-Fi, het eerstvolgende pakket dat aankomt wordt op zichzelf in één keer foutloos ontsleuteld.
- **QUIC-stijl *Header Protection* ("Zero-Magic"):** De eerste bytes (inclusief pakketnummer) worden per pakket gemaskeerd met een hash van de steeds wisselende `Poly1305`-tag achteraan het pakket. Voor Wireshark en elke firewall zijn alle 84 bytes van kop tot staart pure willekeurige ruis zonder één herkenbaar patroon.
- **DoS-Trechter vóór `libopus`:** Elk binnenkomend pakket doorloopt eerst lengte-, slot- en anti-replay-checks (~20 CPU-instructies) en de ultrasnelle `Poly1305`-controle (~400 cycles ≈ 0,1 µs). Eén fout bitje = direct weggooien. De kostbare `libopus`-decoder ziet dus **nooit** één byte van een vreemde.
- **Nul TLS-bloat voor Eduroam:** Zelfs voor de TCP/TLS-443 fallback gebruiken we wat het platform al in huis heeft (Windows `SChannel` in System32, ESP-IDF `esp-tls` in ROM/SDK, en Nginx/Caddy voor een kale C-daemon op twee redundante eigen VPS'en in Amsterdam). Bouwtijd van het hele project blijft ~2 seconden!

---

## Aflevering / Thema 8: 100% Off-Grid tussen Zolder, Woonkamer en Schuur — Als het Internet Platligt

Veel moderne "slimme" apparaten in huis hebben een bizarre eigenschap: zodra de glasvezelkabel in de straat geraakt wordt door een graafmachine, kun je de lamp of deurbel op twee meter afstand niet meer bedienen omdat de cloud-server onbereikbaar is.

Voor een familie-intercom is dat onacceptabel. Stel: jij werkt op zolder, moeder zit beneden in de woonkamer en je zusje is buiten in de schuur aan het klussen (binnen bereik van hetzelfde thuis-Wi-Fi, maar zónder internetroute naar buiten). Dan moet het systeem **100% zelfstandig ("Off-Grid")** werken — zonder handmatig IP-adressen over te typen.

### Waarom Wi-Fi Multicast alléén voor het "vinden" gebruikt mag worden (niet voor de spraak!)
Op 802.11 Wi-Fi worden broadcast- en multicast-pakketten op lage basissnelheid uitgezonden én krijgen ze **geen ontvangstbevestiging (`ACK`) of automatische hertransmissie** van de Wi-Fi-radio. Door een stenen buitenmuur richting een schuur sneuvelt daardoor al gauw een flink deel van multicast-audio.

De truc is een strikte taakverdeling:
1. **Elkaar vinden (elke 5 seconden één pakketje van 108 bytes):** Elk kastje stuurt op al zijn actieve lokale netwerkkaarten een piepklein ontdekkingsbaken naar zowel het **Subnet-Broadcast adres** (bijv. `192.168.1.255:4710`, immuun voor switches met kapotte *IGMP Snooping*) als een vaste **Multicast-groep** (`239.255.85.72:4710`). Zodra de woonkamer één baken uit de schuur hoort, schiet hij direct een **Unicast**-antwoord terug. Binnen één seconde kennen zolder, woonkamer en schuur elkaar.
2. **Praten (100 pakketjes/s via gerichte UDP Unicast):** Alle daadwerkelijke spraak loopt daarna rechtstreeks van IP naar IP over Wi-Fi Unicast — mét volle hardware-hertransmissies en minder dan `2 ms` vertraging.

### Kringen én Encryptie blijven Off-Grid gewoon werken!
Je zou denken dat je zonder server de Kringen of de versleuteling moet uitschakelen, maar met een klein beetje cryptografie hoeft dat helemaal niet:
- Uit het lokale kring-woord in de configuratie (standaard simpelweg `kring = thuis`) berekent elk kastje zelf met `BLAKE2b` dezelfde 32-byte groepssleutel.
- Daarmee pakken de kastjes op zolder, beneden en in de schuur elkaars 108-byte baken uit, lezen elkaars naam en `X25519` publieke sleutel, en schakelen naadloos over op **exact hetzelfde eind-tot-eind versleutelde `'UHUR'` v2 protocol** als over het internet — inclusief de lokale toestemming voor het 30-seconden *Roep & Luister* venster bij moeder!

### De vergeten Off-Grid valkuil: De "1 januari 1970" Klok na Stroomuitval
Nog een klassieker waar veel IoT-producten op sneuvelen: na een stroomstoring in de wijk zonder internet start een ESP32 of Raspberry Pi op zonder *NTP-tijdserver*, waardoor de interne klok op `1 januari 1970` denkt te staan. Protocollen die op kalendertijd of certificaten met verloopdatum leunen, weigeren dan elke dienst.

UHURA gebruikt daarom **nergens in de code kalendertijd**: alle timers tellen puur in relatieve microseconden sinds het opstarten, en een vers willekeurig getal uit de hardware-ruisgenerator (`BootSessionSalt`) bij elke start zorgt dat de beveiliging na een stroomonderbreking direct weer synchroon loopt. Zelfs als er helemáál geen router meer is en er alleen nog een los 12V Wi-Fi access-point aan een accu hangt, geven de kastjes zichzelf een `169.254.x.x` link-local adres en blijven zolder, woonkamer en schuur gewoon verbonden.


---

## Aflevering / Thema 9: Drie Bugs die we Vóór het Compileren Vingen dankzij *Design-First* (en een vleugje 4711)

Tijdens de daadwerkelijke bouw van de Off-Grid LAN Discovery en `'UHUR'` v2 encryptie voor Linux én Windows 11 kwamen tijdens de *Design-First* stap drie subtiele systeemproblemen boven tafel die in een klassiek "eerst typen, later debuggen"-traject uren speurwerk met Wireshark hadden gekost:

1. **De Asymmetrische Knoppen-valkuil bij Automatische Ontdekking:**
   Zonder centrale server ontdekt het kastje op *Zolder* misschien eerst *Ma* (knop 1) en daarna *Zus* (knop 2), terwijl *Ma* eerst *Zus* (knop 1) en daarna *Zolder* (knop 2) hoort opstarten. Als een audiopakket op de draad nog steeds "Ik ben post #1 en ik praat tegen post #2" zou roepen, raken beide kanten compleet in de war — en zou zelfs de `ChallengeNonce` van de 30-seconden welzijnsoproep falen!
   - *De oplossing:* Elk `'UHUR'` v2 pakket wordt **1-op-1 per ontvanger** versleuteld met hun onderlinge `X25519`-sessiesleutel en de welzijns-challenge wordt gebonden aan de onveranderlijke 64-bit `NodeId`'s in plaats van aan knopnummers. Gevolg: elk kastje mag zijn knoppen vrij indelen én *Zus* kan een 1-op-1 gesprek tussen *Zolder* en *Ma* cryptografisch niet eens meeluisteren.
2. **Richtings- en Stroomuitval-botsing van de AEAD Nonce:**
   Twee posten leiden uit `X25519` dezelfde gedeelde sleutel af én beginnen allebei bij pakketteller `1`. Zouden beide richtingen simpelweg teller `1` als nonce gebruiken (of zou de schuur na een stroomstoring zonder klok opnieuw bij teller `1` beginnen), dan hergebruik je een stream-cipher nonce onder dezelfde sleutel — een doodzonde in de cryptografie.
   - *De oplossing:* De 24-byte `XChaCha20` nonce bestaat uit `SenderNodeId (8B) || SenderBootSalt (4B) || PacketCounter (8B) || "UHV2" (4B)`. Daarmee zijn zowel heen- en terugverkeer als koude herstarts na stroomuitval wiskundig gegarandeerd uniek.
3. **Waarom een moderne Windows 11 Ontwikkel-PC op de Verkeerde Netwerkkaart Schreeuwt:**
   Op een Windows 11 pc met WSL2 of Docker draaien onder de motorkap meerdere virtuele switches (`172.x.x.x`) naast de echte Wi-Fi- of Ethernet-adapter (`192.168.x.x`). Een standaard `255.255.255.255` broadcast verdwijnt op Windows rücksichtslos in de virtuele WSL-adapter, zodat de Linux-pc in de kamer ernaast nooit één pakket ziet.
   - *De oplossing:* Zowel op Linux (`ioctl(SIOCGIFCONF)`) als op Windows 11 (`GetIpAddrTable()` uit `iphlpapi.dll`) leest UHURA zónder één enkele `malloc` alle actieve fysieke en virtuele IPv4-adapters uit op een stackbuffer en stuurt het 108-byte ontdekkingsbaken gericht op élk subnet naar buiten. Gevolg: nog geen `911 KB` voor de complete Windows `.exe` (inclusief Opus én Monocypher, `0` externe DLL's) en binnen een fractie van een seconde automatische koppeling.
4. **En waarom poort `4711`?**
   Naast dat UDP-poort `4710` (Discovery) en `4711` (Audio) keurig vrij in de onbevoorrechte *IANA User Ports* liggen, is **`4711`** natuurlijk een knipoog naar het klassieke programmeurs-voorbeeldgetal én naar het flesje *Echt Kölnisch Wasser 4711* op de wastafel bij oma.


---

## Aflevering / Thema 10: Een Zero-Knowledge Internet-Switchboard in Puur C23 (`libc.so.6`-Only) & Waarom Android Straks Gewoon Meedoet

Nadat de eerste praktijktest met zusje slaagde, stelde zij precies de vraag die elke echte gebruiker stelt: *"Kan ik mam ook gewoon vanaf mijn Android-telefoon oproepen als ik mijn laptop niet bij me heb?"* Dat leidde meteen tot twee prachtige architectuurstappen:

### 1. Waarom de Switchboard-server géén Python, Database, OpenSSL of zelfs `libopus` aanraakt
Voor verbinding buitenshuis (vanaf zusjes huis of onderweg op 4G) draaien in een Amsterdams rek eigen Linux-VPS'en. Het verleidelijke standaardpad in 2026 is een webframework met database-replicatie en een zware event-library. Maar voor een kritisch zorg- en familie-hulpmiddel wil je minimale kwetsbaarheid en nul onderhoudsstress:
- **Alleen `libc.so.6` (`ldd uhura-switchboard`):** De volledige server draait op één enkele non-blocking C23 `epoll`-lus met `timerfd` en `signalfd`, zonder `malloc` en zelfs zonder `libopus` te linken. Je kopieert één bestandje naar elke Ubuntu- of Debian-VPS en het draait jarenlang stabiel. Webbeheer (Django) is 100% losgekoppeld via `allowed_kringen.conf` (`SIGHUP`) en een atomaire `/run/uhura/status.json` in RAM: herstart Python, dan valt er **geen milliseconde** spraak weg.
- **Strikte *Need-to-Know* (Zero-Knowledge Tokens):** Uit een kringnaam worden twee gescheiden sleutels afgeleid: `SwitchboardAuthKey` (voor toegang tot de server) en `KringKey` (voor de inhoud van de `112-byte` identiteitskaartjes). Op de VPS hoeft alléén de gehashte `SwitchboardAuthKey` te staan — de server kan daardoor zelf geen kamernamen lezen én nooit een valse `X25519`-sleutel tussen twee familieleden schuiven.
- **Wiskundige Anti-Amplificatie (Stateless Cookie):** Een klassiek gevaar van eigen UDP-servers is misbruik voor DDoS-amplificatie met vervalste bron-IP's. Daarom antwoordt `uhura-switchboard` op een nieuw IP-adres eerst met een piepkleine stateless `BLAKE2b`-cookie van `68 bytes` op een aanvraag van `188 bytes` (verkleiningsfactor `0,36x`, afgedwongen met `static_assert` tijdens het compileren!). Pas nadat de afzender bewijst dat hij op dat IP-adres kan ontvangen, muteert de server zijn tabel en stuurt hij de peer-lijst.
- **De 3-Traps Verbindingsladder zonder Pakket-Race:** Zodra twee posten elkaar via Amsterdam zien, lopen spraak en een welzijnsoproep vanaf de **allereerste milliseconde** gegarandeerd via een blinde `16-byte` Relay-envelop (dus óók dwars door 4G CGNAT), terwijl de periodieke `44-byte` `'UHUR'` v2 heartbeats rechtstreeks op elkaars thuisrouter prikken (*Simultaneous UDP Hole Punching*). Zodra één rechtstreekse heartbeat doorkomt, schakelt de verbinding geruisloos op naar `0 ms` Direct P2P — en bij thuiskomst op hetzelfde Wi-Fi wint direct `LAN`.

### 2. De Verrassing voor veel Ontwikkelaars: Onze C23-Kern draait 1-op-1 op Android!
Veel mensen denken dat je op Android vastzit aan Java/Kotlin voor al je logica. Maar via de **Android NDK** (Clang 17/18) en Androids native C-audiolaag **`AAudio`** compileert onze volledige C23 `src/core/` met **nul regels duplicatie** rechtstreeks naar ARM64-machinecode — zonder Firebase en zonder Google-servers, met een eigen lader-standby schakelaar voor wie continu bereikbaar wil blijven.

### 3. De Praktijkles op de VPS: Waarom `SO_REUSEADDR` op Unicast UDP een Stille Poortkaper is
Bij de allereerste live-test van `uhura-switchboard` op onze eigen VPS (op UDP-poort `4711`) startten we op **diezelfde server** even snel een `uhura --no-audio` testclient op zónder `--port 4712` mee te geven. Er kwam **geen foutmelding**, maar plotseling zag de laptop thuis helemaal niets meer!

De oorzaak bleek een klassieke socket-valkuil die vrijwel elke netwerkprogrammeur uit gewoonte meeneemt vanuit TCP: **`SO_REUSEADDR`**.
- Op **TCP** zet je `SO_REUSEADDR` aan zodat je een server direct na herstart opnieuw kunt binden zonder 60 seconden op oude `TIME_WAIT`-verbindingen te wachten.
- Maar **UDP heeft helemaal geen `TIME_WAIT`!** Op een unicast `SOCK_DGRAM`-socket betekent `SO_REUSEADDR` op Linux en Windows iets heel anders: *laat een tweede proces rustig dezelfde poort binden zonder `EADDRINUSE`*. Daardoor kaapte de testclient op de VPS stilzwijgend al het inkomende UDP-verkeer op poort `4711` weg vóór de Switchboard-daemon (en stuurde zijn eigen registratiepakketten naar zichzelf).
- **De oplossing:** Alleen onze multicast/broadcast discovery-socket op poort `4710` gebruikt `SO_REUSEADDR`. Op alle unicast audio- en Switchboard-sockets (`4711`) is `SO_REUSEADDR` verwijderd (en op Windows vervangen door `SO_EXCLUSIVEADDRUSE`), aangevuld met een `SB_CLI_ERR_SELF_ENDPOINT` self-loop check in `core/` én een directe `SB:OK` verbindingsindicator in de UI. Eén keer starten op een bezette poort geeft nu op de milliseconde precies de tip die je nodig hebt: `Tip: kies een vrije lokale poort met bijv. --port 4712`.

### 4. Waarom Kabel-LAN met `10 ms` (`100 pkt/s`) Werkte, maar Wi-Fi & 4G om `20 ms` (`50 pkt/s`) Vragen
Op een netwerkkabel is de pakketspreiding kleiner dan `0,3 ms`. Maar zodra we over echte **802.11 Wi-Fi en het internet** gingen testen, hoorden we af en toe haperingen terwijl er op de glasvezel géén echt pakketverlies was. Drie subtiele effecten speelden samen:
1. **Wi-Fi bundelt pakketten in bursts (`20–60 ms`):** Elk van die `100` losse `10 ms`-pakketjes per seconde moest apart wachten op zendtijd in de ether. Bovendien had onze eerste jitterbuffer slechts `20 ms` marge én hoogde hij bij een lege buffer het verwachtingsnummer (`next_play_seq`) alvast op — waardoor de nagekomen Wi-Fi-burst 5 ms later als *"te laat"* in de prullenbak belandde en het veiligheidsmarge-kussen de rest van de zin op `0 ms` bleef hangen!
2. **Opus LBRR In-Band FEC werkt optimaal op `20 ms`:** Door van `10 ms` (`100 pkt/s`) naar de wereldwijde VoIP-sweet-spot **`20 ms` (`50 pkt/s`, `36 kbps`)** te gaan met een **zelfherstellende `80 ms` (`4`-frame) jitterbuffer**, halveert de Wi-Fi-drukte, ligt pakket `N+1` altijd op tijd klaar om een weggevallen pakket `N` via Opus FEC naadloos te reconstrueren, en wordt bij een tijdelijke Wi-Fi-stilte `next_play_seq` vastgehouden zodat 0 vertraagde pakketten verloren gaan.
3. **Weg van Windows `WM_TIMER` (`15,6 ms`):** Op Windows 11 tikt een gewone GUI-timer (`SetTimer`) op `15,6 ms`, wat botste met de exacte audioklok. Met `CreateWaitableTimerExW(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)` + `WSAEventSelect` in `MsgWaitForMultipleObjects` én een `40 ms` speaker-prefill blijft de hele app 100% single-threaded zonder mutexen, maar reageert hij binnen `0,1 ms` op elk binnenkomend Wi-Fi-pakket.

### 5. De `"â€”"` Screenshot-Bug op Windows 11: Waarom `<activeCodePage>UTF-8</activeCodePage>` Faalt vanaf `\\wsl.localhost\`
Een scherpe proeflezer zag op onze eerste Windows-screenshot meteen twee klassiekers: een UTF-8 gedachtestreepje (`—`, bytes `E2 80 94`) stond in het venster als **`â€”`** (`CP1252` mojibake), terwijl datzelfde streepje in de titelbalk erboven wél keurig stond — én een lange knoptekst werd aan weerszijden afgekapt.

De "standaard" Microsoft-oplossing lijkt één regeltje in `uhura.manifest`: `<activeCodePage>UTF-8</activeCodePage>`. Maar toen we dat inbakten, bleef **`â€”` hardnekkig staan!** Daar zaten drie geneste valkuilen achter die elke WSL2/MinGW-ontwikkelaar een keer tegenkomt:
1. **CMake + `windres` volgt geen `.manifest` includes:** In een `.rc`-bestand (`1 24 "uhura.manifest"`) genereert `windres` geen dependency-bestand voor Ninja. Zonder een expliciete `OBJECT_DEPENDS` in `CMakeLists.txt` wordt een gewijzigd manifest niet eens opnieuw meegelinkt.
2. **Windows `csrss.exe` leest géén SxS-manifest over `\\wsl.localhost\...`:** Zelfs mét het manifest aantoonbaar in de `.exe` gebakken, bleef `DrawTextA` op `CP1252` draaien wanneer je `build-win\uhura.exe` rechtstreeks vanaf de WSL2 Plan9-netwerkshare (`\\wsl.localhost\Ubuntu-24.04\...`) dubbelklikt (of wanneer Windows zijn *SxS Activation Context Cache* op hetzelfde pad/versienummer hergebruikt). Het Windows-systeemproces `csrss.exe` mag die gebruikersgebonden WSL-share niet openen en negeert stilletjes het hele manifest! De titelbalk werkte alleen omdat die `CreateWindowExW` (echte UTF-16) gebruikte.
3. **Win32 `DT_VCENTER` negeert `DT_WORDBREAK`:** Wie een lange knoptekst met `DT_WORDBREAK | DT_VCENTER` over twee regels wil breken, komt bedrogen uit: GDI ondersteunt `DT_VCENTER` uitsluitend bij `DT_SINGLELINE`.

**Onze vaste regel voortaan (vastgelegd in `AGENTS.md` Invariant #6):** Gebruik op Windows **nooit** meer `*A` ANSI GDI/UI-functies (`DrawTextA`, `CreateFontA`, `MessageBoxA`). Eén kleine zero-`malloc` helper converteert elke UTF-8 string met `MultiByteToWideChar(CP_UTF8, ...)` op een vaste stackbuffer (`wchar_t[256]`) rechtstreeks naar **`DrawTextW`**, en tweeregelige knoppen tekenen twee expliciet verticaal gecentreerde regels met `DT_END_ELLIPSIS`. Werkt altijd en overal — ongeacht netwerkpad, manifest-cache of landinstelling.

### 6. Eerste ESP32 Hardware Bring-Up (`Sonocotta Louder-ESP32 H9`): Drie Verborgen Bommetjes Ontmanteld vóór de Eerste Luidspreker!
Voor het fysieke intercom-prototype kozen we als eerste opstap het **Sonocotta Louder-ESP32 (Rev H9)** board (`ESP32-WROVER-IE` + TI `TAS5805M` stereo Class-D versterker), achter een schone **Multi-Board HAL** (`boards/board_louder_esp32_h9.c`) zodat we later zonder één `#ifdef` in de applicatie kunnen overstappen naar een eigen printplaat.

In plaats van meteen "alles tegelijk" (Wi-Fi + I²S + I²C + versterker) op het bordje los te laten, schreven we eerst **Bring-up Stap B1**: een zelfstandige opstart- en benchmarktest aan alleen een USB-C kabel (`GPIO33 PDN#` hard laag zodat de versterker 100% stil blijft). Binnen tien minuten op `COM8` haalde die kleine zelftest **drie klassieke embedded-valkuilen** boven water die bij een *big-bang* integratie urenlang mysterieus gestotter of crashes hadden veroorzaakt:

1. **ESP-IDF's `DRAM_ATTR` verrassing (`+98 KB` Flash-bloat):** Om onze `65 KB` lock-free audiobuffers (`SpscPcmRing_Owned`) gegarandeerd in interne SRAM te houden tijdens NVS-flash schrijfacties, hadden we ze eerst gemarkeerd met `DRAM_ATTR`. Een blik op `xtensa-esp32-elf-nm` liet zien dat `DRAM_ATTR` (`section(".dram1")`) nul-geïnitialiseerde structs niet in `.bss`, maar in **geïnitialiseerd Flash-`.data`** legt! Zonder `DRAM_ATTR` plaatst de linker gewone `static` variabelen keurig in intern `.dram0.bss` (`0x3ffbb510`) terwijl alléén `EXT_RAM_BSS_ATTR` naar PSRAM (`0x3f800000`) gaat — resultaat: **`98 KB` kleinere firmware (`423 KB`)** en **`203 KB` vrije DMA-SRAM**.
2. **`libopus` C99 VLA's vs. FreeRTOS Task-Stacks (`addr2line` op `silk/NSQ_del_dec.c`):** Met `VAR_ARRAYS=1` gebruikt `libopus` géén `malloc()`, maar legt hij tijdelijke DSP-arrays (`GLOBAL_STACK_SIZE = 120 KB`) als C99 *Variable Length Arrays* midden op de FreeRTOS task-stack — precies de reden waarom *NASA Power of 10* VLA's (`-Wvla`) verbiedt! Met `NONTHREADSAFE_PSEUDOSTACK=1` + `CUSTOM_SUPPORT=1` gaven we `libopus` een eigen statische PSRAM-werkbank (en lieten `opus_alloc` hard op `abort()` klappen als bewijs van `0` `malloc`), waarmee er **`13,4 KB` vrije stackmarge** overbleef.
3. **Van `33,4 ms` naar `11,96 ms` TX / `3,48 ms` RX op `240 MHz` Xtensa LX6:** De desktop-instelling (`Complexity 5`, `20 kHz` Fullband hybride SILK+CELT, Flash op `DIO` `40 MHz`) kostte op één `240 MHz` ESP32-core **`33,4 ms`** voor een frame van `20,0 ms`! Door een zuiver `ENCODER_PROFILE_MCU_SPEECH_FAST` profiel (`8 kHz` Wideband SILK HD-Speech, `Complexity 0`, met behoud van 100% LBRR FEC en volledige `48 kHz` draad-compatibiliteit met Windows/Linux) te combineren met **`80 MHz` `QIO` Flash + `80 MHz` Quad PSRAM**, dook de echte hardware-meting naar **`11,96 ms` TX (`59,7%` van 1 core)** en **`3,48 ms` RX (`17,3%` van 1 core)** — én herkende de gekalibreerde `10:1` spanningsdeler op `GPIO36` (`4,95 V`) automatisch dat het board op USB-C hing zodat het versterkervolume straks in Stap B2 veilig op `25%` begrensd wordt.

---

# CONCEPT-OPZET — nieuwe afleveringen (4–6 december 2026), nog in te vullen

> **Voor de invullende agent:** dit is een raamwerk, nog geen lopende tekst.
> - De **feiten en meetwaarden** hieronder zijn gecontroleerd tegen de hardwarelogs en tests van deze periode; neem ze letterlijk over.
> - `[IN TE VULLEN]` = verhaal, foto of quote van Edwin.
> - Achtergrond: `docs/DESIGN_ESP32_BRINGUP.md` (B2–B5), `docs/DESIGN_MESSAGES.md` (fase 1/1b) en de commits per aflevering.
> - Toon zoals afleveringen 1–10: **menselijk probleem → valkuil → oplossing**, geen commit-opsomming.
> - Per kanaal: **hexnut.net** = verhaal plus werkproces; **Elektor** = hardware, schema, meetwaarden, onderdelenlijst en een kader met valkuilen; **Fontys** = de ontwerpregels als lesstof.

## Aflevering 11 (Elektor-hoofdstuk): Van printplaatje tot pratend kastje — ESP32 bring-up B2 t/m B4
**Kernboodschap:** stap voor stap integreren, met een acceptatietest per stap, vindt de fouten die een *big bang* nooit laat zien.
**Commits:** `6761769` `c8e1565` `191fe51` `f5a64d4` `32cbdfb` `b57fa42` `8dbd623` `708014a` `fd184d3`

Verhaallijn met feiten:
- **B2, versterker (TI TAS5805M):**
  - opstarten precies volgens de datasheet (§7.5.3.1: Hi-Z → 5 ms → FAULTZ → volume → `FAULT_CLEAR` → Play), zonder "plop";
  - **les:** we verwachtten `DIE_ID = 0x95`, maar dat is de TAS5825M. De TAS5805M geeft `0x00`, en de datasheet bevestigde het.
  - Bewezen dat `PDN#` de chip echt uitschakelt.
  - Een geïnjecteerde I²C-fout leidt tot een veilige toestand zonder reboot.
- **B3, microfoons (2× ICS-43434):** Opus-lus op de ESP32: encode gem. **7,4 ms**, decode **2,7 ms**, **85 B** per pakket van 20 ms.
- **B4, wifi + identiteit + fabrieksreset:**
  - **Antenne:** de WROVER-**IE** heeft een externe antenne nodig. Zonder antenne −90 dBm en 229 verzendfouten op ~1060 pakketten; met antenne **−61 tot −65 dBm, 0 fouten**.
  - **Raadsel van 15 pakketten:** unicast-ontvangst stopte na precies 15 pakketten. Oorzaak: A-MPDU-aggregatie bij ontvangst. Oplossing: `CONFIG_ESP_WIFI_AMPDU_RX_ENABLED=n`; daarna ~50 pakketten per seconde (spraakpakketten van ±130 B hebben niets aan aggregatie).
  - **Flash schrijven = stilte:** 20 NVS-writes tijdens audio kostten samen 34 ms (de langste 2,2 ms) en gaven een **gat van 60 ms** in de speaker. Sindsdien de regel: nooit naar flash schrijven tijdens een gesprek (invariant #3).
  - **Fabrieksreset achter pincode 1234:** het "knieoperatie-scenario". Een kastje verhuist tijdelijk naar het nachtkastje van iemand die slecht ter been is, en moet daarna volledig schoon zijn. Daarom wordt de NVS-partitie fysiek gewist en daarna gecontroleerd op 0xFF (invariant #7).
- **B4c, welzijnsoproep op echte hardware:**
  - het venster sloot na 18,05 s (beller sprak weer), 28,40 s en 5,08 s (SW4), en **vanzelf na 30,10 s** = 120 ms voortoon + exact 30,0 s open microfoon;
  - het kloppen op een deur was hoorbaar; de far-field-AGC stond op ×14–×16;
  - de CPU piekte op 25,5 ms per frame van 20 ms, opgevangen door de ringbuffer (0 overruns).
- Kader **"Datasheets offline"**: het hele archief staat in `docs/datasheets/` voor studenten. `[IN TE VULLEN: waarom dat voor onderwijs telt]`

`[IN TE VULLEN: foto Louder-ESP32 met antenne, foto meetopstelling, schermafdruk van een logregel]`

## Aflevering 12 (Elektor plus blog): Knoppen en lampjes voor oma — MCP23017, WS2812 en één rode LED die nooit mag liegen
**Kernboodschap:** voor een privacylampje kies je bewust voor een domme LED.
**Commits:** `c209806` `113c436` `cdf53e3`

- **Keuze:** knoppen via een MCP23017 (I²C, tot 14 knoppen); statuslampjes als **WS2812B-keten** op één pin (`GPIO12`).
  - Voordelen: kleur en helderheid worden instellingen (een **nachtstand** naast het bed, een palet voor kleurenblinden), en er kunnen grote 8 mm LEDs of arcadeknoppen in.
- **De rode MIC AAN-LED blijft een losse LED op een eigen pin.** Een WS2812-keten is serieel: één kapotte LED en alles erachter klopt niet meer, en de kleur is alleen software. Het privacylampje schakelt op exact het punt waar de microfoon opengaat, en **brandt voordat het eerste pakket het huis verlaat**.
- **Datasheetvondst:** ons archief bevatte MCP23017 revisie C (2016). Revisie D (juni 2022) zegt: **GPA7/GPB7 zijn "output only"**. Wie een oude datasheet gebruikt, soldeert daar een knop die niet werkt.
- **Elektronica-details:**
  - 74AHCT1G125 als niveau-omzetter van 3,3 V naar 5 V;
  - RESET en A0–A2 moeten extern vastgelegd zijn;
  - ongebruikte pinnen zijn **ingangen met pull-up**, zodat een later gesoldeerde knop niets kortsluit;
  - het hele LED-frame past in het RMT-geheugen van de ESP32 (21 LEDs × 24 = 504 ≤ 512 symbolen), zodat een flash-write nooit een bit kan uitrekken.
- **Stroomplafond in software:** een wit lampentest-frame zou ±90 mA vragen; op USB wordt dat begrensd tot **59 mA** (budget 60 mA).
- **De WS2812B-datasheet noemt geen stroom per LED.** Dat wordt dus een meetwaarde en geen aanname. `[IN TE VULLEN: meting met multimeter via menu [E]]`
- **Gedrag:**
  - de eerste ingedrukte knop wint;
  - de knop van iemand die offline is, geeft een lage **bonk** (G4 → C4) en verstuurt niets;
  - een spreekknop kan nooit "blijven hangen" als het paneel losraakt (fail-safe: alles los);
  - knop → persoon ligt vast in het kastje (NodeId), nooit op ontdekvolgorde.

`[IN TE VULLEN: aansluitschema/tabel paneel, foto gesoldeerd paneel, onderdelenlijst]`

## Aflevering 13 (blog, kernverhaal): "Zus wacht op antwoord" — gemiste berichten zonder het protocol te breken
**Kernboodschap:** je even uit de kamer → het bericht van zus gemist. Hoe voeg je dat toe zonder de live-spraak aan te raken?
**Commits:** `e269174` `145338a` `3d21ce4`

- **Ontwerpbesluit:** *live intercom* en *spraakbericht* zijn twee diensten. Het live pad (jitterbuffer, spreek/luister-regeling, welzijnsvenster) blijft ongewijzigd, en fase 1 heeft **geen protocolwijziging** nodig.
- **De menselijke inbreng (een quote waard):** het eerste ontwerp zou bij elk normaal gesprek de **laatste spreker** een melding laten achterlaten. Edwin zag dat direct ("ik spreek met ma, ma zegt 'einde bericht'... komt mijn intercom dan op 'missed call' te staan?"). Oplossing: de **gespreksregel**: alleen een bericht dat een gesprek *opent* (2 minuten geen contact) en binnen 60 s geen antwoord krijgt, telt als "onbeantwoord". Beide tijden zijn lokale instellingen, geen protocol.
- **Paars pulseren** wordt de *ene* knipperbetekenis: "iemand zocht contact en wacht op antwoord". De eis "geen knippercodes" is bewust aangepast.
- **Privacyvondst tijdens het bouwen:** de audio uit ma's kamer tijdens het welzijnsvenster ging de lucht in **zonder** start-signaal en zonder welzijnsvlag. Een naïeve inbox zou het kloppen in haar kamer als "bericht" hebben bewaard. Opgelost in de kern: alleen een gewone spreekbeurt met een eigen start mag bewaard worden. Een test bewijst: nul berichten na een volledig welzijnsvenster.
- **Regels:**
  - alleen in RAM, nooit in flash;
  - elke manier van wissen overschrijft de audiobytes;
  - beluisterde berichten verdwijnen na 24 uur;
  - nummers voor fase 2/3 (ontvangstbevestiging, berichten bewaren en later afleveren) zijn alvast **gereserveerd** in het protocol.
- **Hardwaretest:**
  - 4 berichten van "zus" → één wachtende persoon, 44 KB;
  - terugluisteren foutloos (0 verborgen gaten);
  - terugpraten wist de melding;
  - het normale gesprek gaf aan geen van beide kanten een melding.

`[IN TE VULLEN: scenario-illustratie (keuken / gang / telefoon in de zak), schermafdruk berichtenlijst]`

## Aflevering 14 (blog plus Fontys): Waarom je Windows-melding niet verschijnt — en een eigen meldingsvenster van 80 regels
**Kernboodschap:** "Windows zegt OK" betekent niet "de gebruiker ziet het". Meet en toon het, en bouw een terugval.
**Commits:** `26b5138` `dc92937`

- `Shell_NotifyIconW` gaf **"ok 1/1"** (aangenomen), maar er verscheen geen ballon en geen pictogram, ook niet met "niet storen" uit. Op Windows 11 belanden nieuwe systeemvakpictogrammen vaak verborgen.
- **Aanpak:** eerst diagnose zichtbaar maken (status in het venster, `F9` = testmelding), daarna een **eigen meldingsvenster**: rechtsonder, altijd bovenop, **neemt geen focus over** (de spatiebalk om te spreken blijft werken), paarse pulserende rand, verdwijnt zodra je antwoordt.
- **Gebruikersfeedback uit de test:** "Terugpraten" deed zichtbaar niets (het selecteerde alleen het doel). Het is nu **ingedrukt houden = terugpraten**, net als op het kastje.
- **Gedeelde kern:** dezelfde `MessageService` draait op de ESP32 en in `uhura.exe`, dus de regels staan op één plek. Windows krijgt één geheugenarena (`VirtualAlloc`) bij het opstarten, gewist bij afsluiten. De microfoon blijft dicht tijdens het afspelen (Defender en het microfoonicoon blijven stil).
- **Feit:** `uhura.exe` blijft statisch gelinkt (±1,0 MB), alleen met Windows-systeem-DLL's. `[IN TE VULLEN: actualiseer het "800 KB" uit aflevering 5]`

`[IN TE VULLEN: schermafbeelding uhura.exe met paarse rij en meldingsvenster]`

## Aflevering 15 (Fontys / werkproces): Mens en agent in het lab
**Kernboodschap:** de agent bouwt en meet; de mens brengt de situatie, het oordeel en de stekker.

- **Ontwerp eerst, dan code** (AGENTS.md):
  - elke stap begint met een ontwerp en keuzes met een advies, en gaat pas verder na goedkeuring;
  - daarna een test per stap op de hardware;
  - vondsten die zo boven kwamen: de privacylek in het welzijnsvenster, de gespreksregel, de datasheetrevisie.
- **Tests op de host:** 28 deterministische tests, die op Linux én als Windows-`.exe` draaien (vanuit WSL), plus Debug-runs met asserts aan. Een property-test vond een deling door nul in het stroomplafond.
- **Praktische trucs:**
  - USB-doorgifte naar WSL (`usbipd`);
  - een logger die toetsen doorgeeft via een named pipe: de poort opnieuw openen reset het board en wist de berichten in RAM;
  - nooit een poort openen die de gebruiker in minicom heeft (`fuser`-controle).
- **Eerlijke missers als leermoment:**
  - een wifi-netwerk dat uit stond werd eerst niet opgemerkt;
  - een test die te zwak geformuleerd was, is aangescherpt.

  `[IN TE VULLEN: Edwins kijk op samenwerken met een agent]`

---
