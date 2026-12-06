# Functie-ontwerp: gemiste oproepen, terugluisteren en spraakberichten

**Status:** ontwerp en roadmap (2026-12-06). Nog niets gebouwd. De nummers van pakketsoorten en de vlagbits van het baken zijn **gereserveerd** (§6).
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
- **"Niet beantwoord":** geen antwoord en geen knopdruk van ma binnen *T*<sub>gemist</sub> (voorstel 60 s) na `TALK_END`.
- **Lampje:** de persoon-LED van zus krijgt een **eigen vaste kleur** (voorstel: paars = "wilde je spreken").
  - Voorrang: **geel (praat nu) > paars (gemist) > groen (online) > uit**.
  - Geen knipperen, conform REQUIREMENTS §1.3 ("geen knippercodes"). Het palet is instelbaar, voor kleurenblinden.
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
6. **Begrensd** (AGENTS.md regel 1): vaste ringen en geen malloc. Bij een volle ring wordt het oudste **beluisterde** bericht als eerste weggegooid; niet-beluisterde berichten pas als laatste.

## 5. Fasering

| Fase | Inhoud | Protocol | Core |
|---|---|---|---|
| **1** | bewaren aan de ontvangerskant, paars lampje, berichtenknop, Win11-melding | **geen wijziging** | rij met ontvangstgebeurtenissen in `IntercomCore` (additief) + nieuw `MessageInbox_Owned` |
| **2** | `TALK_RECEIPT` ("aangekomen: N van M frames") en `TALK_HEARD` ("beluisterd"); de afzender ziet ✓ / ✓✓ | 2 pakketsoorten + vlagbit `CAP_RECEIPTS` | kleine pure module voor de ontvangststatus |
| **3** | spraakberichten met bewaren en afleveren | 4 pakketsoorten + vlagbit `CAP_MESSAGES` | `MessageOutbox_Owned` + `MessageTransfer` (puur, host-getest) |
| **4** | telefoons wekken (FCM/APNs) via de centrale server | bericht tussen server en app, buiten `'UHUR'` | geen; alleen server en app |

**Fase 1 lost het dagelijkse scenario (S1/S2) op zonder protocolwijziging en komt daarom eerst.**

### 5.1 Fase 1 in core (schets, ter goedkeuring bij de bouw)
- **`IntercomCore`**: een begrensde **rij met ontvangstgebeurtenissen**, uitgelezen door de platformlaag.
  - Gebeurtenissen: `RX_TALK_STARTED {sender, session, flags}`, `RX_TALK_FRAME {sender, session, seq, opus}`, `RX_TALK_ENDED {sender, session}`.
  - Gevuld **na** ontsleutelen, maar **vóór** de jitterbuffer, uit de pakketten die al ontsleuteld zijn. Het live pad verandert niet.
  - Stromen met `CARE_CALL` leveren **geen** frame-gebeurtenissen (regel 1).
- **`MessageInbox_Owned`** (puur, zonder malloc, in PSRAM op het kastje): ring van max. *N* berichten × max. *L* seconden Opus.
  - Per bericht: afzender-`NodeId`, sessie, ontvangsttijd (monotone klok), duur, en de status `nieuw` / `gemist` / `beluisterd`.
  - Gedrag:
    - `on_local_activity()` (eigen spreekbeurt of knopdruk) markeert recente berichten als beantwoord;
    - `tick(now)` zet `nieuw` op `gemist` na *T*<sub>gemist</sub>;
    - `next_unheard()` geeft het volgende bericht om af te spelen;
    - `missed_by_node()` voedt het lampje.
- **Afspelen**: met een **eigen** Opus-decoder op de luidspreker, net als de loopback van B3. Alleen als het kastje in de stand LISTENING staat; een binnenkomende live spreekbeurt breekt het afspelen af (live gaat altijd voor).
- **Paneel**: `PanelLedStatus.missed` (`PanelChannelMask`) + `PanelPalette.person_missed`; `PANEL_BUTTON_ROLE_MESSAGES` in de knopbeslisser.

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

## 7. Open vragen
1. **Meerdere kastjes bij ma:** moet "paars" overal uitgaan als ze het bericht in de keuken heeft gehoord? Dan delen haar kastjes de status `TALK_HEARD` onderling (fase 2).
2. ***T*<sub>gemist</sub>:** 60 s na `TALK_END`, of direct "gemist" als er niemand antwoordt?
3. **Hoe lang bewaren** op het kastje: bijvoorbeeld de laatste 10 berichten, max. 60 s per bericht, max. 24 uur volgens de monotone klok?
4. **Privacy van "beluisterd"** (fase 2): mag de afzender zien dat ma het nog niet beluisterd heeft? Lokaal instelbaar per kastje, in de lijn van invariant #5?
5. **All-Call-berichten:** bewaren als "gemist van zus aan iedereen", of alleen persoonlijke spreekbeurten?
