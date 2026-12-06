# Functie-ontwerp: gemiste oproepen, terugluisteren en spraakberichten

**Status:** **fase 1 gebouwd en op de hardware getest** (2026-12-06: A6.1, A6.2, A6.3 en A6.7 geslaagd zonder paneel; paneel en welzijnstest A6.4 volgen). Fases 2–4 zijn ontwerp. De nummers van pakketsoorten en de vlagbits van het baken zijn **gereserveerd** (§6).
**Aanleiding:** je loopt even de kamer uit en precies dan praat zus via het kastje. Dat bericht mis je helemaal, en je ziet ook niet dát iemand je zocht. In de Windows 11- en Android-app speelt hetzelfde: het geluid staat niet altijd aan, en de telefoon zit in je broekzak.

---

## 1. Kernbesluit: twee diensten, gescheiden

| | **Live intercom** (bestaat) | **Spraakbericht** (nieuw) |
|---|---|---|
| Doel | nu met elkaar praten | later horen wat je gemist hebt |
| Transport | real-time UDP, verliesgevoelig, jitterbuffer van 80 ms | betrouwbaar: aanbieden → brokken → bevestigen → klaar |
| Bewaren | nooit | begrensd, alleen in RAM/PSRAM op het kastje |
| Core-modules | `IntercomCore`, `JitterBuffer`, `DuplexGate` | nieuw: `MessageInbox_Owned`, later `MessageOutbox_Owned` |

**Regel:** een spraakbericht loopt **nooit** door het live pad. De live keten (jitterbuffer, spreek/luister-regeling, welzijnsvenster van 30 s) blijft ongewijzigd en houdt dezelfde timing. Wat erbij komt, is uitsluitend een toevoeging ernaast.

## 2. Wat het protocol vandaag al biedt

| Aanwezig | Ontbreekt |
|---|---|
| Afzender betrouwbaar bekend: AEAD per datagram, `NodeId` | **Ontvangstbevestiging**: de afzender weet niet of het aankwam |
| `TalkSessionId` per druk op de spreekknop + `BootSessionSalt` van de afzender: samen een **unieke bericht-id** zonder klok | **"Beluisterd"-status** |
| `TALK_START` / `TALK_END` (2× verstuurd), vlaggen `ALL_CALL` en `CARE_CALL` | **Bewaren en later afleveren** als de ontvanger offline is |
| Onbekende pakketsoort na ontsleutelen wordt gedropt (`WIRE_CRYPTO_ERR_BAD_INNER_FORMAT`): oude kastjes vallen niet om | **Aankondigen wat een post kan**: het baken heeft 7 vrije vlagbits (alleen `0x01 UNICAST_REPLY` is in gebruik) |

## 3. Scenario's

### S1. Ma loopt even weg terwijl zus praat (het meest voorkomend)
- Het kastje heeft de spreekbeurt **ontvangen en afgespeeld**, maar niemand hoorde het.
- Dit is een zaak van de ontvanger alleen: **geen protocolwijziging** (fase 1).
- **Bewaren:** de laatste binnenkomende spreekbeurten worden als **Opus-frames** bewaard, niet als PCM. Dat is ongeveer 4,25 KB/s, dus 5 minuten ≈ 1,3 MB in PSRAM.
- **"Onbeantwoord"** (niet "gemist": ook als ma het live hoorde maar niet reageerde, wacht zus misschien nog), met de **gespreksregel**:
  - Een bericht van X **opent een gesprek** als ik in de 2 minuten daarvoor niet tegen X heb gesproken. Anders is het een **antwoord** in een lopend gesprek: bewaard, maar nooit een melding. Zo laat de laatste spreker van een normaal gesprek bij de ander nooit een melding achter.
  - Een opener zonder antwoord van mij binnen 60 s wordt **onbeantwoord**.
  - Beide tijden zijn **lokale instellingen** van de ontvanger (`MessageInboxConfigParams`), niet het protocol.
- **Lampje:** de persoon-LED van zus **pulseert langzaam paars** (1 s per "ademhaling", tussen 15 % en 100 %).
  - Voorrang: **geel (praat nu) > paars pulserend (onbeantwoord) > groen (online) > uit**.
  - Pulseren is de **ene** knipperbetekenis uit REQUIREMENTS §1.3: "iemand zocht contact en wacht op antwoord". Het palet is instelbaar, voor kleurenblinden.
- **Terugluisteren:** een eigen **berichtenknop** (`PANEL_BUTTON_ROLE_MESSAGES`; het paneel heeft nog vrije ingangen).
  - Elke druk speelt het volgende niet-beluisterde bericht, het oudste eerst, met een korte aankondigingstoon.
  - **Niet** "kort tikken op de persoonknop": voor ouderen te makkelijk te verwarren met ingedrukt houden om te spreken.
- **Terugpraten:** de persoonknop ingedrukt houden, zoals nu. Dat wist "paars" voor die persoon.

### S2. De Win11-app is geminimaliseerd of het geluid staat uit
- De app draait, dus dit werkt net als S1: lokaal bewaren, plus een **Windows-melding** "Zus probeerde je te bereiken" met afspelen en terugpraten.
- **Geen protocolwijziging** (fase 1).

### S3. De ontvanger is echt offline (kastje uit, wifi weg, app dicht)
- Nu gaat het bericht verloren. Sinds B5c geeft de knop van iemand die offline is een bonk, en verstuurt hij niets.
- Daarvoor is **bewaren en later afleveren** nodig (fase 3). **Voorstel: de afzender bewaart.**
  - Het kastje of de app van de **afzender** houdt het bericht vast en levert het af zodra de ontvanger weer online is (baken op het LAN, of NodeCard via de centrale server).
  - **Geen opslag op een server:** het blijft zero-knowledge en werkt ook **zonder internet** (alleen het LAN).
  - Kastjes staan altijd aan, dus kastje → telefoon werkt goed. Telefoon → kastje werkt zolang de app actief blijft tot het bericht is afgeleverd.
- Met bewaren en afleveren wordt de bonk vervangen door een keuze: "*Zus is nu niet bereikbaar, spreek een bericht in*" (UX nog uit te werken).

### S4. Android of iOS in de broekzak
- Het besturingssysteem bevriest UDP-sockets van apps op de achtergrond (Doze / App Standby). **Live bereikbaarheid op een telefoon in de zak is niet te garanderen: dat is een harde grens.**
- **Wekken via de centrale server** (fase 4): de server stuurt een FCM/APNs-bericht met **alleen een verzegelde blob**, gesloten met de sleutel van de kring. Google/Apple zien dus alleen het tijdstip.
  - De app wordt wakker, haalt het bericht bij de afzender op (S3) en toont "Zus heeft je een bericht gestuurd".
- **Zonder internet** (alleen het LAN) kan een telefoon in de zak **niet** gewekt worden. Dit noemen we expliciet in de handleiding.

## 4. Regels (vast te leggen vóór de bouw)
1. **Welzijnsaudio wordt nooit bewaard.** Een stroom met `WIRE_FLAG_CARE_CALL`, en alles uit het welzijnsvenster (`AUTO_REPLY_TX`), is voor **elke** ontvanger "alleen live". Kastje, app of server mag dit niet opnemen. Anders wordt het welzijnsvenster ongemerkt een opname van ma's kamer.
2. **Bewaar alleen wat iemand bewust aan jou stuurt.** De eigen microfoon wordt nooit opgenomen, alleen binnenkomende spreekbeurten van een persoon.
3. **Op het kastje alleen in RAM/PSRAM, nooit in flash.** Dat volgt uit invariant #3 (flash-writes zetten audio stil) en #7 (verhuizen = schoon). Na stroomuitval zijn de berichten weg; dat is acceptabel. Apps mogen versleuteld op schijf bewaren.
4. **Geen kalendertijd in het protocol** (invariant #2).
   - Leeftijd telt de **ontvanger** zelf met `MonotonicTimeUs` ("12 min geleden").
   - Na een herstart is de leeftijd onbekend; dat wordt getoond als "voor de herstart".
   - Apps mogen de systeemtijd van het apparaat **alleen in hun weergave** gebruiken.
5. **Vooruit-compatibel.** Onbekende pakketsoorten worden stil gedropt (dat gebeurt al), en wat een post kan, kondigt hij aan via de vlagbits van het baken. Een afzender gebruikt een nieuwe dienst alleen bij een post die hem aankondigt. Oude en nieuwe kastjes werken zo naast elkaar in één kring.
6. **Begrensd** (AGENTS.md regel 1): vaste ringen en geen malloc. De audio staat in één doorlopende ring en wordt FIFO overschreven (uit het midden weggooien kan niet). De status "onbeantwoord" staat **per persoon apart** van de audio, dus het lampje blijft kloppen ook als de audio al is overschreven.

## 5. Fasering

| Fase | Inhoud | Protocol | Core |
|---|---|---|---|
| **1** | bewaren aan de ontvangerskant, paars lampje, berichtenknop, Win11-melding | **geen wijziging** | rij met ontvangstgebeurtenissen in `IntercomCore` (additief) + nieuw `MessageInbox_Owned` |
| **2** | `TALK_RECEIPT` ("aangekomen: N van M frames") en `TALK_HEARD` ("beluisterd"); de afzender ziet ✓ / ✓✓ | 2 pakketsoorten + vlagbit `CAP_RECEIPTS` | kleine pure module voor de ontvangststatus |
| **3** | spraakberichten met bewaren en afleveren | 4 pakketsoorten + vlagbit `CAP_MESSAGES` | `MessageOutbox_Owned` + `MessageTransfer` (puur, host-getest) |
| **4** | telefoons wekken (FCM/APNs) via de centrale server | bericht tussen server en app, buiten `'UHUR'` | geen; alleen server en app |

**Fase 1 lost het dagelijkse scenario (S1/S2) op zonder protocolwijziging en komt daarom eerst.**

### 5.1 Fase 1: gebouwd (2026-12-06)

**Vondst bij de bouw (privacy):** de audio uit een welzijnsvenster (`AUTO_REPLY_TX`) gaat de lucht in **zonder `TALK_START` en zonder `CARE_CALL`-vlag**, met de sessie-id van de vorige gewone spreekbeurt. Zonder maatregel zou de beller het kloppen in ma's kamer als bericht kunnen bewaren. Opgelost **in core, zonder protocolwijziging** (`rx_talk_tracker`):
- Alleen een spreekbeurt die met een gewone `TALK_START` begint, opent. Audio telt alleen voor die open (afzender, sessie), en een gesloten sessie gaat nooit opnieuw open.
- Alles met de `CARE`-vlag levert geen enkele gebeurtenis op.
- Start ik zelf een welzijnsoproep naar X, dan sluit eerst een eventueel nog open spreekbeurt van X (bijvoorbeeld als de `TALK_END` verloren ging).
- Een spreekbeurt zonder frames gedurende 2 s sluit vanzelf.
- `test_care_listen` bewijst: na een volledig welzijnsvenster heeft **geen enkel** kastje een berichtgebeurtenis.

**Core** (puur, zonder malloc, host-getest):
| Module | Rol |
|---|---|
| `rx_talk_tracker` | in `IntercomCore`: begrensde rij van 32 gebeurtenissen (`STARTED` / `FRAME` met een kopie van het Opus-frame / `ENDED`), uit te lezen met `IntercomCore_pop_rx_event()`. Het live pad blijft gelijk. |
| `message_inbox` | status per persoon (gespreksregel, 60 s / 120 s instelbaar, "alles gezien") + 10 berichten van max. 60 s in een Opus-ring van 1 MB, frames geïndexeerd op `seq` (volgorde, duplicaten en gaten goed), kortere spreekbeurten dan 0,4 s worden niet bewaard |
| `message_player` | eigen Opus-decoder, PLC voor gaten, 5 ms fade-in/fade-out, gebruikersvolume, `stop()` voor live audio |
| `panel_gesture` | berichtenknop: kort = afspelen, 2 s ingedrukt = "alles gezien" (gaat af tijdens het vasthouden) |
| `panel_leds` | `unanswered`-masker, paars in het palet, `PanelLeds_pulse_level()` (1 s, 10 stappen per seconde) |

**ESP32 (Louder):**
- `EspPsramMessagesArena_Owned` (~1,2 MB PSRAM, alleen in RAM). De inbox blijft bewaard over `[t]`/`[T]` heen, en is weg na een stroomonderbreking.
- Na elke tick: de rij gaat naar de inbox, de deadlines worden bijgewerkt, en de speler wordt in de speakerframe gemengd. **Live gaat altijd voor:** zodra er een live spreker is of het kastje niet in LISTENING staat, stopt het afspelen met een fade.
- De knopbeslisser meldt START en STOP als "lokaal gesprek", met de `NodeId`'s van de werkelijke doelen.
- **Paneel:** GPA6 = berichtenknop. De LED van de afzender brandt geel zolang zijn bericht speelt. Paars werkt op `NodeId` via de knopkoppeling, dus ook als die persoon offline is.
- **Serieel:** `[m]` volgende afspelen, `[M]` alles gezien, `[l]` lijst. De statusregel toont aantallen, de buffer, overschreven/te kort, en rij vol.

**Tests:**
- `test_rx_talk_tracker`, `test_message_inbox` (13 scenario's, waaronder "de laatste spreker geeft geen melding", "laat antwoord", "twee openers", All-Call, ring-overschrijving en instelbare tijden), `test_message_player`, `test_panel_gesture`, pulsen in `test_panel_leds`, en de privacycontrole in `test_care_listen`.
- Resultaat: Linux **27/27** (Debug met asserts en Release) en Windows **27/27**. De ESP32-build is schoon.

**Op de hardware (2026-12-06, Louder zonder paneel, `uhura.exe` als "zus", wifi −60 dBm):**
- Opstarten: 1,8 MB PSRAM vrij na de berichtenarena van 1,2 MB. `[l]` leeg, `[m]` zonder berichten → bonk.
- **A6.1 ✓** Zus sprak 4× (1,2–6,3 s) zonder antwoord.
  - `[BERICHT] onbeantwoord: iemand zocht contact en wacht op antwoord`.
  - `[l]`: 4 berichten, alle "opent gesprek", samen **één** onbeantwoorde persoon; 44 KB buffer.
  - Een te korte druk (< 0,4 s) werd niet bewaard (`te kort 1`).
- **A6.2 ✓** `[m]` speelde het oudste bericht (1,52 s, 0 PLC-frames). De gebruiker hoorde het uit het kastje, en het bericht stond daarna op "beluisterd".
- **A6.3 ✓** SW4-antwoord (aan ALLEN) → `onbeantwoord: 0`. De berichten 2–4 bleven "NIEUW" (niet afgespeeld). Dat is correct: terugpraten is niet hetzelfde als beluisteren.
- **A6.7 ✓** Het normale gesprek: eerst SW4 → zus, daarna antwoordde zus via `uhura.exe` (5,02 s).
  - Haar bericht werd ingedeeld als **"antwoord"** (geen opener), dus de 60 s-teller startte niet.
  - Daarna 60 s lang `onbeantwoord 0`, en 0 meldingen.
- Ring-fouten: rij vol 0, overschreven 0. LEDs: 7994 frames, 0 fouten.

**Nog te doen op hardware:**
- **A6.1 (paneel):** het paarse pulseren zelf zien, zodra het paneel gesoldeerd is.
- **A6.2 (rest):** een live gesprek breekt het afspelen af; de berichtenknop zelf.

- **A6.4:** na een welzijnsoproep is er geen bericht bijgekomen.
- **A6.5:** 2 s ingedrukt → alles uit.
- **A6.6:** de 11e opname duwt de oudste eruit; het lampje blijft.


### 5.1b Fase 1b: uhura.exe (2026-12-06)
**Core `message_service`** (nieuw): de platformvrije lijm tussen `IntercomCore` en de berichtenmodules.
- Wat erin zit:
  - gebeurtenissen naar de inbox;
  - deadlines;
  - afspelen gemengd in de speaker, met live voorrang;
  - eigen gesprekken voor de gespreksregel;
  - `play` / `play_next` / `delete` / `mark_all_seen`.
- Het kastje en uhura.exe gebruiken hem allebei, dus de regels staan op één plek.
- `test_message_service` draait het volledige scenario met twee echte versleutelde cores.

**uhura.exe:**
- **Geheugen:** één `VirtualAlloc` bij het opstarten (±1,25 MB, nooit op de stack). Bij afsluiten `SecureZeroMemory` en vrijgeven. Mislukt het, dan werkt de intercom zonder berichten.
- **Elk spreekpad** (Spreken, Welzijn, spatie, "Houd: terug") gaat via `win_set_ptt()`, dus elk antwoord telt.
- **Postenlijst:** paars pulserende LED en de tekst "wacht op antwoord"; geel zolang het bericht van die persoon speelt.
- **Berichtenblok** (4 nieuwste): ▶ = afspelen, **"Houd: terug"** (ingedrukt houden = alleen tegen die persoon praten), **[×]** (wissen) en **"Alles gezien"**. Toetsen: `M` = afspelen, `Shift+M` = alles gezien.
- **Meldingen:**
  - **Eigen meldingsvenster** rechtsonder: altijd bovenop, neemt geen focus (`WS_EX_NOACTIVATE`), paarse pulserende rand. Het blijft tot er geantwoord is, klikken opent UHURA.
  - De taakbalk knippert (`FlashWindowEx`).
  - Daarnaast een systeemvakballon (`Shell_NotifyIconW`, `NOTIFYICON_VERSION_4`).
  - **Vondst:** op de testpc nam Windows de ballon aan (`ok 1/1`), maar toonde hem niet, en het pictogram stond niet zichtbaar in het systeemvak. Daarom is het eigen venster de hoofdroute. `F9` geeft een testmelding, en de kop toont de diagnose (`melding ok n/m`).
- **Unicode:** alle nieuwe tekst gaat via `MultiByteToWideChar(CP_UTF8)` naar `*W` (invariant #6). Alleen Windows-systeem-DLL's (`SHELL32` erbij).

**Getest door de gebruiker (2026-12-06, Louder als "Ma"):**
- de opname en het paarse pulseren werken;
- het eigen meldingsvenster werkt.
- Twee vondsten, opgelost:
  - "Terugpraten" maakte de afzender alleen het doel; het is nu ingedrukt houden;
  - de systeemvakballon werd niet getoond (zie hierboven).

**Opruimen en [×]** (na de gebruikersvraag "hoe verdwijnen oude berichten?"):
- `MessageInbox_delete()` en `heard_expiry` (standaard 24 h na ontvangst, alleen beluisterde berichten).
- `wipe_frames()` maakt bij elke vorm van verdwijnen de Opus-bytes en lengtekoppen nul.
- Tests: verwijderen (bytes nul, het lampje blijft), veroudering (beluisterd weg na 24 h, niet-beluisterd blijft), en verdringing (bytes nul). Linux en Windows **28/28**.

### 5.2 Fase 3: betrouwbare overdracht (schets)
- Overdracht in de bestaande v2-AEAD. **De crypto verandert niet**: elke (her)verzending krijgt een nieuwe `PacketCounter`, dus het anti-replayvenster blijft gewoon werken.
- `MSG_OFFER {msg_id, duur, frames, bytes}` → `MSG_CHUNK {msg_id, chunk_idx, 4 Opus-frames}` → `MSG_ACK {msg_id, bitmap van ontbrekende brokken}` → `MSG_DONE`.
- Omvang: 30 s ≈ 1500 frames ≈ 130 KB ≈ 375 brokken van ~350 B. Dat blijft ruim onder de MTU, ook via 4G en de centrale server.
- `msg_id` = (`NodeId` van de afzender, `BootSessionSalt`, `TalkSessionId`), uniek zonder klok.
- De afzender bewaart tot `MSG_DONE` of tot zijn eigen limiet (aantal of leeftijd volgens zijn monotone klok).

## 6. Reserveringen (nu vastgelegd, nog niet gebouwd)

**Pakketsoorten** (`PacketKind`, binnen de versleutelde header). Nummers 1–8 zijn in gebruik:

| Nr | Naam | Fase |
|---|---|---|
| 9 | `PACKET_KIND_TALK_RECEIPT` | 2 |
| 10 | `PACKET_KIND_TALK_HEARD` | 2 |
| 11 | `PACKET_KIND_MSG_OFFER` | 3 |
| 12 | `PACKET_KIND_MSG_CHUNK` | 3 |
| 13 | `PACKET_KIND_MSG_ACK` | 3 |
| 14 | `PACKET_KIND_MSG_DONE` | 3 |

**Vlagbits van het baken** (`LanBeaconFlags`, versleuteld in het baken van 108 B; de grootte blijft gelijk):

| Bit | Naam | Betekenis |
|---|---|---|
| `0x01` | `BEACON_FLAG_UNICAST_REPLY` | in gebruik |
| `0x02` | `BEACON_FLAG_CAP_RECEIPTS` | ondersteunt fase 2 |
| `0x04` | `BEACON_FLAG_CAP_MESSAGES` | ondersteunt fase 3 |
| `0x08`–`0x80` | — | vrij |

De gereserveerde nummers staan ook als commentaar in `include/core/wire_proto.h` en `include/core/lan_beacon.h`, zodat niemand ze intussen voor iets anders gebruikt. Pas bij het bouwen worden het echte enum-waarden, met tests.

## 7. Besluiten (2026-12-06)
1. **Meerdere kastjes bij ma:** in fase 1 werkt elk kastje voor zich. Delen via `TALK_HEARD` volgt in fase 2.
2. **Onbeantwoord:** een opener zonder antwoord binnen **60 s**. Het gesprek blijft **120 s** open na mijn laatste beurt. Beide zijn lokaal instelbaar en komen niet in het protocol.
3. **Bewaren:** 10 berichten, max. 60 s per bericht, 1 MB, alleen in RAM. **Beluisterde** berichten verdwijnen 24 uur na ontvangst (`heard_expiry`, lokaal instelbaar); niet-beluisterde blijven tot ze beluisterd zijn of verdrongen worden. In de GUI kan een bericht met **[×]** direct weg. **Elke manier van verdwijnen overschrijft eerst de audiobytes met nullen**: [×], veroudering, verdringing door het 11e bericht, en overschrijving in de ring. Het lampje vervalt **niet** vanzelf: alleen door antwoorden, "alles gezien" of stroomuitval. Wissen telt niet als antwoord.
4. **Zichtbaarheid voor de afzender:** fase 2.
5. **All-Call:** wordt bewaard en telt als onbeantwoord; een antwoord via "iedereen" telt ook als antwoord.
6. **Knipperen:** ja, langzaam pulseren, met één vaste betekenis (REQUIREMENTS §1.3 aangepast).
