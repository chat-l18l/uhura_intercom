# Ontwerp: `'UHUR'` v2 Beveiliging, Zero-Magic Stealth, NAT-Traversal & Kringen

**Status:** Volledig geïmplementeerd & geverifieerd in C23 (`'UHUR'` v2 AEAD, Off-Grid `LAN_BEACON`, Zero-Knowledge `uhura-switchboard` `epoll` server én `SwitchboardClient` met Dual-VPS failover — `11/11` unit-testsuites groen op Linux & Windows 11).  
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

### 2.2 Onze oplossing: Per-Datagram AEAD + QUIC-stijl *Header Protection* (~134 bytes bij 20 ms)
Om zowel **100% bestand te zijn tegen UDP packet loss / reordering** als **volledig onherkenbaar ("Zero-Magic")** te zijn op Wireshark en firewalls, wordt elk UDP-pakket **volledig zelfstandig** verpakt:

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|         Gemaskeerd Slot/Kring-Hint (4B) + Pakket-IV (8B)      |  Bytes 0..11:
|         (ge-XORd met BLAKE2b(HeaderKey, Poly1305Tag))         |  Lijkt 100% random!
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|         ChaCha20 Versleutelde 'UHUR' Header + Opus Frame      |  Bytes 12..N (~106B):
|         (16B interne metadata + ~90B Opus 20ms @ 36 kbps)     |  100% versleuteld
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               |
+                  128-bit Poly1305 Authenticatie-Tag           +  Laatste 16 Bytes:
|                  (bewijst afzender & integriteit)             |  Onvervalsbaar MAC
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

- **Totale UDP-payload tijdens spreken (`20 ms` / `50 pkt/s`):** ~`12 + 16 + 90 + 16 = ~134 bytes` (`~162 bytes` op de draad incl. `28 B` IPv4+UDP-header; slechts `24 bytes` extra crypto-overhead t.o.v. de `20 B` v1-header, en een leeg `HEARTBEAT`-pakket is exact `44 bytes` UDP-payload).
- **100% Immuun voor Packet Loss & Reordering:**
  - Er is **géén doorlopende stream-state** tussen opeenvolgende pakketten.
  - Bij ontvangst kijkt de ontvanger eerst naar de laatste `16 bytes` (`Poly1305Tag`), berekent in één snelle `BLAKE2b`-slag het 12-byte header-masker, haalt het echte `64-bit Pakket-IV` + afzender-slot tevoorschijn en verifieert/ontsleutelt het pakket met `ChaCha20-Poly1305`.
  - Vallen er onderweg 1, 10 of 5.000 pakketten weg, of komen pakket `16` en `15` omgedraaid binnen? Elk binnenkomend pakket heeft zijn eigen IV en tag bij zich en wordt **direct op zichzelf foutloos ontsleuteld**, waarna onze `JitterBuffer` de volgorde herstelt.
- **Nul herkenbare bytes op het netwerk ("Zero-Magic"):**
  - Omdat de `16-byte Poly1305Tag` bij elk pakket verandert, verandert ook het masker over de eerste 12 bytes bij **elk pakket**. Op Wireshark zijn alle ~134 bytes van kop tot staart niet te onderscheiden van willekeurige ruis (of QUIC / HTTP/3 verkeer op UDP poort `443`).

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

### 4.3 Automatische Pad-keuze op Één Gedeelde, Exclusief Gebonden UDP-Socket
1. **Exclusieve Unicast Poortbinding & Self-Loop Guard:** Alleen de multicast/broadcast discovery-socket op poort `4710` deelt zijn poort (`SO_REUSEADDR`). De unicast audio/switchboard-socket (`4711`) gebruikt **geen `SO_REUSEADDR`** op Linux (`uhura` én `uhura-switchboard`) en dwingt **`SO_EXCLUSIVEADDRUSE`** af op Windows 11, aangevuld met `SB_CLI_ERR_SELF_ENDPOINT` in `SwitchboardClient_add_server`. Zo kan een lokaal gestart tweede proces nooit ongemerkt UDP-pakketten wegkapen, en toont `SwitchboardClient_uplink_state` live of de Switchboard-sessie actief is (`SB:OK` / `SB: Verbonden`).
2. Elke **15 seconden** stuurt een kastje vanaf zijn unicast UDP-socket een kort versleuteld registratiepakketje naar het Switchboard (inclusief zijn lokale LAN-IP). Het Switchboard verifieert eerst stateless het bron-IP via een `68 B` cookie-challenge en deelt daarna de peer-lijst per Kring uit.
3. **Direct LAN (`0 ms` omweg):** Staan twee kastjes in hetzelfde huis (*Ma-Beneden* en *Ma-Boven*), dan wint het directe LAN-pad binnen 1 ms.
4. **Direct WAN via Simultaneous UDP Hole Punching (`0 ms` omweg):** De 15s `'UHUR'` v2 heartbeats naar elkaars `WAN IP:poort` prikken beide thuisrouters (KPN/Ziggo/Odido) naar elkaar open en houden het NAT-pad warm. Verandert een router 's nachts van IP, dan werkt *Authenticated Roaming* het adres direct bij.
5. **Eduroam / CGNAT Relay Fallback (`+6..12 ms` via Amsterdam):** Zolang directe UDP-probes nog niet zijn doorgekomen (zoals achter *Symmetric NAT* of CGNAT), loopt spraak direct via blinde `16 B`-enveloppen over UDP `4711`/`443` (en in een volgende stap optioneel uitgaande **TCP/TLS `443`** met `TCP_NODELAY`) via het Amsterdamse Switchboard.

---

## 5. Volledige Off-Grid LAN Discovery Specificatie (0% Internet, 0% Server, 0% NTP)

### 5.1 Doelscenario ("Zolder ↔ Woonkamer ↔ Schuur")
Wanneer de internetverbinding buiten het huis uitvalt (of op een boerderij, schip, camper of bouwplaats waar alleen een lokaal Wi-Fi netwerk hangt op `192.168.x.x`, `10.x.x.x` of zelfs zonder DHCP op `169.254.x.x`), moeten alle intercoms binnen hetzelfde lokale netwerk elkaar **volledig zelfstandig** vinden en veilig met elkaar blijven praten — inclusief *Kringen* en het *30-seconden Roep & Luister* recht.

### 5.2 De 802.11 Wi-Fi Regels: Alleen *Vinden* via Broadcast/Multicast, *Praten* via Unicast
1. **Waarom audio nooit over Wi-Fi Multicast gaat:** 802.11 Wi-Fi verstuurt broadcast/multicast op lage basissnelheid zónder Link-Layer `ACK` of hertransmissie. Door een buitenmuur richting een schuur geeft dat zwaar pakketverlies. Daarom gaat **uitsluitend** het 5-seconden ontdekkingsbaken over broadcast/multicast, en loopt alle audio + heartbeat direct over **betrouwbare UDP Unicast**.
2. **Dubbele Verzending per Netwerkkaart (Subnet-Broadcast + Multicast):**
   - Sommige switches/mesh-repeaters knijpen IPv4-multicast af door gebrekkige *IGMP Snooping*, terwijl een pc met meerdere netwerkkaarten (zoals Windows 11 met een virtuele WSL2-switch) algemene `255.255.255.255` pakketten vaak op de verkeerde adapter verstuurt.
   - Daarom stuurt elke node zijn baken elke **5 seconden** op **élke actieve niet-loopback IPv4-adapter** naar twee doelen op poort `UHURA_LAN_DISCOVERY_PORT = 4710`:
     1. **Gerichte Subnet-Broadcast:** `(adapter_ip & adapter_mask) | (~adapter_mask)` (bijv. `192.168.1.255:4710` of `10.0.0.255:4710`).
     2. **Administratieve Multicast-groep:** `239.255.85.72:4710` (`85='U'`, `72='H'`).
   - *Nul-`malloc` interface-opvraging per platform:* Linux via `getifaddrs()`/`ioctl(SIOCGIFCONF)`, Windows 11 via `GetIpAddrTable()` (`iphlpapi.dll` op een stackbuffer), ESP32 via `esp_netif_get_ip_info()` met `CONFIG_LWIP_AUTOIP=y` zodat ook routerloze `169.254.x.x` link-local netwerken werken.
3. **Directe Unicast-Echo (< 1 seconde koppeltijd):**
   - Ontvangt post B een geldig baken van post A zonder `BEACON_FLAG_UNICAST_REPLY` (of van een onbekende/herstarte sessie), dan stuurt post B **onmiddellijk éénmalig een Unicast-baken terug** mét `BEACON_FLAG_UNICAST_REPLY` naar het bron-IP van post A. Zelfs als broadcast maar één kant op door een Wi-Fi repeater komt, kennen beide posten elkaar direct!

### 5.3 Off-Grid Kring-Sleutel & Exacte 108-Byte `LAN_BEACON` Layout
Er is geen centrale server nodig om Kringen en encryptie op het LAN te laten werken:
- Uit elke ingestelde kringnaam (standaard `"thuis"` indien niet ingevuld, max `UHURA_MAX_KRINGEN = 4` per kastje) leidt het kastje lokaal een 32-byte sleutel af:
  `KringKey = BLAKE2b_256("UHURA-KRING-V2:" || kring_naam)`
- Het baken wordt versleuteld en geauthenticeerd met Monocypher's `crypto_aead_lock` (`XChaCha20-Poly1305` met 24-byte random nonce):

| Byte-offset | Grootte | Veld | Toelichting |
|---:|---:|---|---|
| `0..23` | `24 B` | `RandomNonce` | Uit OS/hardware RNG (voorkomt elk herhalend patroon op de draad). |
| `24..27` | `4 B` | `InnerMagic` *(versleuteld)* | `'U','H','L','N'` — pas zichtbaar ná succesvolle ontsleuteling met `KringKey`. |
| `28` | `1 B` | `Version` *(versleuteld)* | `0x02`. |
| `29` | `1 B` | `BeaconFlags` *(versleuteld)* | Bit 0 = `BEACON_FLAG_UNICAST_REPLY`. |
| `30..31` | `2 B` | `AudioUdpPort` *(versleuteld)* | Big-endian unicast poort waarop dit kastje `'UHUR'` v2 spraak ontvangt (bijv. `4711`). |
| `32..35` | `4 B` | `BootSessionSalt` *(versleuteld)* | Willekeurig 32-bit getal getrokken bij opstarten (zie §5.4). |
| `36..43` | `8 B` | `SenderNodeId` *(versleuteld)* | Eerste 8 bytes van `BLAKE2b(PublicKey)` — vaste wereldwijde identiteit. |
| `44..75` | `32 B` | `SenderPublicKey` *(versleuteld)* | `X25519` publieke sleutel om direct de 1-op-1 sessiesleutel te berekenen. |
| `76..91` | `16 B` | `StationName` *(versleuteld)* | Leesbare naam (bijv. `"Zus - Schuur"`). |
| `92..107` | `16 B` | `Poly1305Tag` | 128-bit authenticatie-tag onder `KringKey`. |

**Totaal:** Exact **`108 bytes`** per 5 seconden (`static_assert(UHURA_LAN_BEACON_BYTES == 108U)`).

### 5.4 De "Zero-Wall-Clock" Regel (Immuun voor Ontbrekende NTP-Klok na Stroomuitval)
Bij een stroomstoring zonder internet staat de klok van ESP32-kastjes en Raspberry Pi's zonder batterij bij herstart op `1 januari 1970`. Daarom geldt in heel UHURA:
1. **Nooit wandklok-tijd (`time()` / kalenderdatum) gebruiken** in certificaten, sessies of timeouts — uitsluitend relatieve ticks sinds opstarten (`MonotonicTimeUs`).
2. **Anti-Replay Reset via `BootSessionSalt`:** Wanneer het kastje in de schuur herstart, begint zijn pakketteller weer bij `0`, maar trekt zijn hardware-RNG een **nieuwe `BootSessionSalt`**. Zodra een geauthenticeerd baken (of handshake) met die nieuwe `BootSessionSalt` binnenkomt, reset de ontvanger veilig het 64-bit anti-replay schuifvenster voor die peer zonder dat er een klok aan te pas komt.
3. **Naadloze Samenwerking LAN + Internet:** In de `PeerTable` van elk kastje bewaart een peer zowel zijn `lan_endpoint` (gevoed door `LAN_BEACON`) als zijn `wan_endpoint` (gevoed door het Switchboard). Zolang `lan_endpoint` vers is (< 16s geleden gehoord), kiest de verzender **altijd het directe lokale Wi-Fi pad** — valt buiten de glasvezel van KPN weg, dan loopt elk gesprek tussen zolder, woonkamer en schuur zonder één hapering door!
