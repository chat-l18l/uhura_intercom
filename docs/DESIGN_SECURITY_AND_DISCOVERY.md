# Ontwerp: `'UHUR'` v2 Beveiliging, Zero-Magic Stealth, NAT-Traversal & Kringen

**Status:** Architectuurplan voor Fase 3 & 4 (nog geen v2 C-code geschreven)  
**Kernvereiste:** Volledige eind-tot-eind encryptie, immuniteit tegen CPU-DoS en firewall-filtering (DPI), 100% bestand tegen pakketverlies, **zonder zware externe bibliotheken** (bouwtijd blijft ~2 seconden).

---

## 1. Minimale Dependency-Voetafdruk ("Nul Grote Libraries")

Het hele beveiligings-, Kringen- en NAT-traversal ontwerp voegt **géén enkel groot extern pakket** toe aan het project:

| Onderdeel | Gekozen Oplossing | Omvang & Afhankelijkheden |
|---|---|---|
| **Cryptografie in `src/core/`** (`X25519`, `ChaCha20-Poly1305`, `BLAKE2b`) | **[Monocypher 4.x](https://monocypher.org/)** (`monocypher.c` + `monocypher.h` direct in de repo, `CC0`/`BSD-2` licentie) | Slechts **2 losse C-bestanden (~2.300 regels, ~15 KB gecompileerd)**, `0` `malloc`, `0` globals, compileert in `< 0,1 s` op Linux, Windows én ESP32. |
| **Willekeurige getallen (CSPRNG bij sleutel-aanmaak)** | Standaard OS/Hardware RNG in de dunne HAL | - **Linux:** `getrandom()` (libc)<br>- **Windows 11:** `BCryptGenRandom()` (`bcrypt.dll` in System32)<br>- **ESP32:** `esp_fill_random()` (hardware RNG) |
| **STUN, Kringen & UDP Hole Punching** | Eigen compact binair protocol op dezelfde UDP-socket | **0 externe libraries** (geen JSON-parsers, geen `libnice`/`coturn`). |
| **Eduroam TCP/TLS-443 Fallback (Trap 4)** | Reeds ingebouwde OS/SDK TLS-stacks + Nginx/Caddy op VPS | - **ESP32:** ingebouwde ESP-IDF `esp-tls` (`mbedTLS` in ROM/SDK)<br>- **Windows 11:** ingebouwde Windows `SChannel` / `WinHTTP` (`0` extra DLL's!)<br>- **Amsterdam Switchboard VPS:** Nginx/Caddy TLS-voorportaal voor een kale C-daemon (`uhura-switchboard`). |

> **Conclusie:** `libopus` blijft de **enige** echte externe bibliotheek van het hele project!

---

## 2. `'UHUR'` v2 Pakketopbouw: Bestand tegen Packet Loss én Onzichtbaar voor DPI

### 2.1 Waarom standaard WireGuard en Tailscale wél herkend worden door Firewalls
- **WireGuard** begint elk datapakket met de vaste 4 bytes `0x04 0x00 0x00 0x00` (en elke handshake met `0x01 0x00 0x00 0x00` van exact 148 bytes).
- **Tailscale DISCO** (hole-punching) begint elk pakket letterlijk met de vaste 6 bytes `"TS💬"` (`0x54 0x53 0xf0 0x9f 0x92 0xac`).
- Strenge *Deep Packet Inspection (DPI)* firewalls herkennen en blokkeren die vaste patronen in één regel.

### 2.2 Onze oplossing: Per-Datagram AEAD + QUIC-stijl *Header Protection* (~84 bytes totaal)
Om zowel **100% bestand te zijn tegen UDP packet loss / reordering** als **volledig onherkenbaar ("Zero-Magic")** te zijn op Wireshark en firewalls, wordt elk UDP-pakket **volledig zelfstandig** verpakt:

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|         Gemaskeerd Slot/Kring-Hint (4B) + Pakket-IV (8B)      |  Bytes 0..11:
|         (ge-XORd met BLAKE2b(HeaderKey, Poly1305Tag))         |  Lijkt 100% random!
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|         ChaCha20 Versleutelde 'UHUR' Header + Opus Frame      |  Bytes 12..N (~56B):
|         (ca. 16B interne metadata + ~40B Opus spraak)         |  100% versleuteld
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               |
+                  128-bit Poly1305 Authenticatie-Tag           +  Laatste 16 Bytes:
|                  (bewijst afzender & integriteit)             |  Onvervalsbaar MAC
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

- **Totale UDP-payload tijdens spreken:** ~`12 + 56 + 16 = ~84 bytes` (tegenover ~`60 bytes` onversleuteld in v1 — slechts `24 bytes` crypto-overhead!).
- **100% Immuun voor Packet Loss & Reordering:**
  - Er is **géén doorlopende stream-state** tussen opeenvolgende pakketten.
  - Bij ontvangst kijkt de ontvanger eerst naar de laatste `16 bytes` (`Poly1305Tag`), berekent in één snelle `BLAKE2b`-slag het 12-byte header-masker, haalt het echte `64-bit Pakket-IV` + afzender-slot tevoorschijn en verifieert/ontsleutelt het pakket met `ChaCha20-Poly1305`.
  - Vallen er onderweg 1, 10 of 5.000 pakketten weg, of komen pakket `16` en `15` omgedraaid binnen? Elk binnenkomend pakket heeft zijn eigen IV en tag bij zich en wordt **direct op zichzelf foutloos ontsleuteld**, waarna onze `JitterBuffer` de volgorde herstelt.
- **Nul herkenbare bytes op het netwerk ("Zero-Magic"):**
  - Omdat de `16-byte Poly1305Tag` bij elk pakket verandert, verandert ook het masker over de eerste 12 bytes bij **elk pakket**. Op Wireshark zijn alle ~84 bytes van kop tot staart niet te onderscheiden van willekeurige ruis (of QUIC / HTTP/3 verkeer op UDP poort `443`).

---

## 3. Bescherming tegen Valse Pakketten & CPU-Uitputting (DoS-Trechter)

Om te voorkomen dat een aanvaller een 240 MHz ESP32 of een VPS-server platlegt door neppakketten te sturen die `libopus` of de state-machine in zouden gaan, doorloopt élk pakket vier goedkope controles vóór er ooit audio wordt aangeraakt:

1. **Lengte-filter (`44 .. 300 bytes`):** Kost ~2 CPU-instructies → daarbuiten direct negeren.
2. **Header-ontmaskering & Lokale Slot-check (`1..16`):** Kost één mini-hash + tabel-lookup → onbekend slot direct negeren.
3. **64-bit Anti-Replay Schuifvenster (zoals WireGuard / RFC 6479):** Is het pakketnummer al gezien of te oud? Kost ~10 bit-instructies → direct negeren.
4. **Constante-tijd `Poly1305` MAC-verificatie:** Kost slechts ~400 CPU-cycles (`< 2 µs` op ESP32, `< 0,1 µs` op Linux/Windows). Faalt ook maar één bit? **Direct weggooien.**

> **Gevolg:** `libopus`, de `JitterBuffer` en het `30s Roep & Luister` mechanisme krijgen **uitsluitend** wiskundig bewezen authentieke pakketten van jouw eigen kring-genoten te zien. Op de Switchboard-VPS begrenst een lichtgewicht token-bucket bovendien elk IP op max. ~250 pakketjes/s (normale spraak is 100 pakketjes/s).

---

## 4. Kringen, NAT Hole Punching & Dual-VPS Redundantie (Amsterdam)

### 4.1 Configuratie voor de Eindgebruiker
Elk apparaat genereert bij eerste opstart zelf zijn `X25519` sleutelpaar (`NodeId`). In `uhura.txt` (of het ESP32 instelportaal) verdwijnen alle IP-adressen en handmatige poorten:

```ini
name = Zus
server = uhura1.hexnut.net, uhura2.hexnut.net
kring = gezin-oetelaar-9f4k-2m8p
kring = schoonma-7x3p-9q2w
```

### 4.2 Dual-Server Redundantie in Eigen Beheer
Met meerdere eigen Linux-VPS'en met vaste IPv4-adressen in Amsterdam krijgt elk kastje standaard een **primaire én backup Switchboard-server** mee:
- Nederlandse round-trip tijd via Amsterdam bedraagt slechts **~5 tot 8 ms**.
- Wordt VPS 1 herstart voor onderhoud, dan schakelen alle kastjes binnen enkele seconden automatisch over op VPS 2.

### 4.3 Automatische Pad-keuze op Één Gedeelde UDP-Socket
1. Elke **15 seconden** stuurt een kastje vanaf zijn enige UDP-socket een kort versleuteld registratiepakketje naar het Switchboard (inclusief zijn lokale LAN-IP). Het Switchboard ziet het publieke NAT-adres (`WAN IP:poort`) en deelt de peer-lijst per Kring uit.
2. **Direct LAN (`0 ms` omweg):** Staan twee kastjes in hetzelfde huis (*Ma-Beneden* en *Ma-Boven*), dan wint het directe LAN-pad binnen 1 ms.
3. **Direct WAN via Simultaneous UDP Hole Punching (`0 ms` omweg):** De 15s `'UHUR'` v2 heartbeats naar elkaars `WAN IP:poort` prikken beide thuisrouters (KPN/Ziggo/Odido) naar elkaar open en houden het NAT-pad warm. Verandert een router 's nachts van IP, dan werkt *Authenticated Roaming* het adres direct bij.
4. **Eduroam / CGNAT Relay Fallback (`+6..12 ms` via Amsterdam):** Komen directe UDP-probes na 3 pogingen niet door (zoals achter *Symmetric NAT* of geblokkeerde UDP op **Eduroam**), dan schakelt die peer-koppeling automatisch over naar blinde doorgeleiding van dezelfde versleutelde ~84-byte pakketjes via UDP `443` of uitgaande **TCP/TLS `443`** (`TCP_NODELAY`) via het Amsterdamse Switchboard.
