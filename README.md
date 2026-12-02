# CanBusCOMAdapter

Firmware PlatformIO per trasformare un **M5Stack CoreS3 SE** con l'unità **M5Stack Unit CAN isolata (CA-IS3050G)** in un adattatore **USB ↔ CAN** che il PC vede come una normale **porta COM**.

Il firmware emula il **Seeed Studio USB-CAN Analyzer** (codice 114991193, lo stesso dispositivo venduto come Waveshare USB-CAN-A). Funziona quindi con il software Windows "USB-CAN Analyzer" e con `python-can` (`interface="seeedstudio"`). In più riconosce da solo il protocollo **SLCAN/Lawicel**, così funziona anche con SavvyCAN, CANHacker, `python-can` (`interface="slcan"`) e Linux `slcand`.

## Hardware

| Componente | Note |
|---|---|
| M5Stack CoreS3 SE | ESP32-S3, porta USB-C nativa |
| M5Stack Unit CAN (U085) | transceiver isolato CA-IS3050G, alimentato a 5 V dal Grove |

**Collegamento:** cavo Grove dalla **Port A (rossa)** del CoreS3 SE alla Unit CAN.

| Filo Grove | Segnale Unit CAN | GPIO CoreS3 SE |
|---|---|---|
| nero | GND | GND |
| rosso | 5V | 5V (abilitato dal firmware) |
| giallo | CAN_TX | **G2** |
| bianco | CAN_RX | **G1** |

Lato bus collega CAN_H, CAN_L e GND alla morsettiera della Unit CAN. Il bus deve essere terminato con 120 Ω a entrambe le estremità: se l'adattatore è a un'estremità, verifica la terminazione della Unit CAN.

Se usi la Port B o C tramite una base, cambia `CAN_TX_PIN` e `CAN_RX_PIN` in [include/config.h](include/config.h).

## Compilare e caricare

1. Installa VS Code e l'estensione **PlatformIO IDE** (VS Code la propone all'apertura della cartella).
2. Apri la cartella del progetto in VS Code.
3. Collega il CoreS3 SE via USB-C.
4. In PlatformIO premi **Upload** (oppure da terminale):

```bash
pio run -e cores3se -t upload
```

La piattaforma è fissata a `espressif32@6.11.0` (Arduino-ESP32 2.0.17), con le librerie M5Unified 0.2.29 e M5GFX 0.2.36. Al primo build PlatformIO scarica tutto in automatico.

Se il caricamento non parte, metti la scheda in **download mode**: tieni premuto il tasto di reset per circa 3 secondi finché il LED verde si accende, poi rilascia e ripeti l'upload.

## Uso

Dopo l'avvio Windows mostra una nuova porta, "Dispositivo seriale USB (COMx)", con il driver di sistema: non serve installare driver. Il baud rate impostato nel software è indifferente (USB nativo).

Se serve che la porta compaia come **"USB-SERIAL CH340"**, come l'adattatore Seeed originale, usa l'ambiente `cores3se-ch340` (vedi [Ambiente CH340](#ambiente-ch340-riconosciuto-come-usb-serial-ch340)).

### Software Seeed / Waveshare "USB-CAN Analyzer"

1. Apri la porta COM del CoreS3 SE (baud rate qualsiasi, ad esempio 2000000).
2. Scegli velocità, tipo di frame, modalità e filtri, poi premi **Set and Start**.
3. Le impostazioni vengono salvate in flash. All'accensione successiva il canale CAN riparte con le stesse impostazioni.

In alternativa al software puoi configurare tutto dalla [pagina web](#configurazione-via-wifi): le impostazioni valgono per entrambi, vince l'ultima salvata.

Di fabbrica i frame ricevuti vengono inoltrati al PC subito all'accensione, come l'originale. Se usi anche programmi SLCAN, puoi disattivare l'opzione "Invia i frame al PC subito all'accensione" nella pagina web: i frame partono solo dopo il primo comando Seeed (**Set and Start**, oppure l'apertura da python-can), così un programma SLCAN che apre la porta non riceve frame binari.

I frame arrivati mentre nessun programma legge la porta vengono scartati: chi apre la porta riceve traffico attuale, non uno storico.

### python-can (protocollo Seeed)

```python
import can
bus = can.Bus(interface="seeedstudio", channel="COM5", bitrate=500000)
bus.send(can.Message(arbitration_id=0x123, data=[1, 2, 3], is_extended_id=False))
print(bus.recv(1.0))
bus.shutdown()
```

python-can invia sempre l'opzione "Send once": un frame che perde l'arbitraggio o non riceve ACK non viene ritrasmesso, come sull'originale. Se serve la ritrasmissione automatica usa il protocollo SLCAN, oppure il software Seeed con "Send once" disattivato.

### python-can (protocollo SLCAN)

```python
import can
bus = can.Bus(interface="slcan", channel="COM5", bitrate=500000)
```

- python-can traduce `bitrate=750000` in `S7`, che questo adattatore (come Lawicel e Linux) esegue a **800 kbit/s**. `bitrate=800000` viene rifiutato da python-can: per 800k usa `bitrate=750000`.
- Per altri bitrate usa `timing=can.BitTiming.from_sample_point(f_clock=8_000_000, bitrate=..., sample_point=87.5)`, che viene inviato come `sxxyy`.

### SavvyCAN

Aggiungi una connessione di tipo **LAWICEL** sulla porta COM. In SavvyCAN V220 conviene impostare *Preferences → Time Keeping → System Clock*, perché i timestamp seriali di quella versione sono difettosi.

### Linux (SocketCAN)

```bash
sudo slcand -o -s6 -t hw /dev/ttyACM0 can0 && sudo ip link set can0 up
```

### Schermo e touch

Lo schermo mostra sempre protocollo attivo, bitrate, stato del canale (OPEN/CLOSED/ERROR) e modalità. Le altre righe si scelgono dalla [pagina web](#configurazione-via-wifi):
- stato del bus (error active/warning/passive/bus-off) e contatori TEC/REC
- frame RX/TX totali e al secondo
- errori, arbitraggi persi, frame persi in ricezione e in trasmissione (`Lost RX … TX …`, vedi [Frame persi](#frame-persi))
- attività del PC e formato dati
- area frame: **ultimi frame** (elenco che scorre) oppure **tabella per ID** (una riga per ID con ultimo valore e periodo; gli ID fermi da 2 secondi diventano grigi), filtrabile per direzione (ricevuti, inviati, entrambi)

I frame del bus compaiono anche senza PC collegato (per esempio con un alimentatore USB): l'adattatore funziona anche come monitor CAN autonomo.

In basso c'è una barra con cinque tasti:

| Tasto | Funzione |
|---|---|
| **WiFi** | accende/spegne la rete WiFi di configurazione (verde = attiva) |
| **QR** | mostra un QR code per collegarsi alla rete WiFi, con nome e password (solo con WiFi acceso; tocca per chiudere) |
| **Light** | luminosità configurata / bassa |
| **Reset** | azzera i contatori e cancella lo storico dei frame |
| **Sniff** | apre la pagina sniffer (sotto) |

Se è impostato lo spegnimento automatico, il primo tocco riaccende solo lo schermo.

#### Pagina sniffer

Mostra a tutto schermo i frame passati dall'adattatore, uno per riga, dal più vecchio (in alto) al più recente (in basso): tempo in secondi dall'accensione, **R** ricevuto dal bus / **T** inviato dal PC, ID, DLC e dati. I frame ricevuti sono azzurri, quelli inviati verdi.

Lo storico tiene gli ultimi 131072 frame (in PSRAM): circa 20 minuti a 100 frame/s, 16 secondi a bus da 1 Mbit/s pieno. I frame più vecchi vengono sovrascritti. Si cancella con **Reset** dalla pagina principale.

| Comando | Effetto |
|---|---|
| **▲ / ▼** | una pagina più vecchia / più recente. Tenendo premuto si ripete e accelera: dopo 1,5 s salta 10 pagine alla volta, dopo 3 s 100, dopo 5 s 1000 |
| trascinare la lista | la lista segue il dito (verso il basso = frame più vecchi) |
| barra a destra | toccala o trascinala per andare subito a quel punto dello storico |
| **Top** | il frame più vecchio |
| **Pause / Live** | ferma la lista su quello che si vede / torna a seguire i frame nuovi |
| **Main** | torna alla pagina principale |

- In alto **LIVE** (verde) indica che la lista segue i frame nuovi. **PAUSED** (arancione) indica che è ferma, con quanti frame più recenti ci sono (`-1234 / 45678`).
- Scorrendo verso l'alto la lista si ferma da sola; tornando in fondo con ▼ riprende a seguire i frame nuovi.
- Mentre la lista è ferma la registrazione continua: se il bus è molto carico, i frame che stai guardando possono essere sovrascritti. In quel caso la vista passa ai più vecchi ancora disponibili.
- La pagina mostra tutti i frame; il filtro di direzione delle impostazioni Display vale solo per la pagina principale.

"PC: active" indica traffico con il PC negli ultimi 3 secondi, "PC: not reading" che il PC ha smesso di leggere (porta chiusa) e i frame vengono scartati.

### Configurazione via WiFi

Il CoreS3 può creare una propria rete WiFi con una pagina di configurazione: non serve il software Seeed né un altro programma.

1. Tocca **WiFi** sul display: il tasto diventa verde e compare la riga `WiFi CAN-Adapter-XXXX 192.168.4.1`.
2. Tocca **QR** e inquadra il codice con il telefono, oppure collegati a mano alla rete `CAN-Adapter-XXXX` con la password mostrata.
3. La pagina si apre da sola (portale captive). Se non succede, apri **http://192.168.4.1** nel browser.

La pagina mostra lo stato in tempo reale e i **frame in tempo reale**:
- un riquadro con barra di scorrimento elenca i frame man mano che passano: tempo, RX/TX, ID, DLC, dati.
- Scorrendo verso l'alto la lista si ferma e si può leggere con calma; tornando in fondo, o con **Vai agli ultimi**, riprende a seguire i frame nuovi.
- **Pausa** ferma l'aggiornamento, **Pulisci** svuota il riquadro, **Salva .txt** scarica i frame mostrati.
- Si può filtrare per direzione (RX, TX) e per ID (esadecimali separati da virgola).
- La pagina tiene gli ultimi 5000 frame. Dopo una pausa recupera quelli arretrati. Se resta indietro di più di 5000 frame (bus molto carico) salta ai più recenti e lo segnala con una riga `----- N frame non mostrati -----`.
- Il riquadro usa il WiFi: per il massimo throughput a 1 Mbit/s con bus carico mettilo in pausa o chiudi la pagina.

La pagina permette di configurare:

| Sezione | Impostazioni |
|---|---|
| CAN | velocità, modalità (Normal, Loopback, Silent, Loopback + silent), ritrasmissione automatica, filtro e mask, formato dati verso il PC, lista ID (ricevi solo / blocca), invio frame all'accensione, protocollo all'accensione |
| SLCAN | bitrate predefinito per `O`, timestamp, risposta z/Z |
| Display | luminosità, schermo capovolto, righe da mostrare, area frame (ultimi frame / tabella per ID / nascosta), direzione dei frame, spegnimento automatico dello schermo |
| WiFi | nome rete, password, canale, accensione automatica del WiFi |

- **Salva** applica subito tutto e lo memorizza nella memoria permanente (NVS, l'equivalente dell'EEPROM sull'ESP32): resta anche dopo lo spegnimento.
- **Azzera contatori**, **Ripristina impostazioni** (CAN e display tornano ai valori di fabbrica; le credenziali WiFi restano) e **Riavvia** sono in fondo alla pagina.
- Le impostazioni CAN sono le stesse che invia il software Seeed: se poi premi "Set and Start" nel software, vince quella. Se il PC cambia le impostazioni mentre la pagina è aperta, al salvataggio la pagina non le sovrascrive: salva display e WiFi, ricarica i valori CAN attuali e ti chiede di controllarli.
- Il canale CAN viene riaperto solo se cambiano velocità, modalità o ritrasmissione. Filtro, lista ID, formato e opzioni di display/WiFi si applicano senza interrompere il bus. In modalità SLCAN le nuove impostazioni valgono dal prossimo `O` inviato dal programma.
- Salvare mentre il bus è molto carico può far perdere qualche frame: la scrittura in flash ferma per pochi millisecondi entrambi i core, compresa la ricezione CAN.
- **Password:** alla prima accensione del WiFi viene generata una password casuale, salvata e mostrata con il tasto QR. Si può cambiare dalla pagina (8-63 caratteri).
- Il WiFi è spento di default all'accensione. Per averlo sempre attivo, spunta "Attiva il WiFi all'accensione".
- **Prestazioni:** WiFi e server web girano sul core 0, mentre il CAN ha il core 1 tutto per sé (vedi [Core del processore](#core-del-processore)): il traffico WiFi non rallenta la ricezione CAN. Il WiFi divide però il core 0 con la USB: per il massimo throughput verso il PC a 1 Mbit/s con bus carico conviene spegnere il WiFi quando non serve.

## Protocolli supportati

### Seeed USB-CAN Analyzer (binario)

| Comando PC → adattatore | Supporto |
|---|---|
| `AA 55 12 …` impostazioni CAN + frame a lunghezza variabile | sì |
| `AA 55 02 …` impostazioni CAN + frame fissi a 20 byte | sì |
| `AA 55 13 / 03 …` bitrate manuale (campi STM32 a 36 MHz) | sì, convertito al bitrate più vicino (errore massimo 1 %) |
| `AA 55 04 …` richiesta stato bus | sì: risponde con REC, TEC, bus-off, error passive, error warning |
| `AA <info> <id> <dati> 55` frame dati variabile | sì (standard, esteso, remote) |
| `AA 55 01 …` frame dati fisso a 20 byte | sì |
| `AA 55 10 / 11 …` lista ID in ricezione (massimo 100 ID) | sì (0x10 = ricevi solo questi ID, 0x11 = blocca questi ID) |
| `AA 55 06 …` baud rate della porta COM | accettato e ignorato (USB) |
| `AA 55 07 …`, `AA 55 32 / 34 …` modalità trasparente, funzioni offline | ignorati |
| altri comandi `AA 55 …` di lunghezza sconosciuta (liste offline V8.00) | non supportati, scartati fino a una pausa dell'host |

- **Velocità:** 1M, 800k, 500k, 400k, 250k, 200k, 125k, 100k, 50k, 20k, 10k, 5k.
- **Modalità:**
  - Normal
  - Loopback: trasmette senza bisogno di ACK e riceve i propri frame
  - Silent: solo ascolto, nessun effetto sul bus
  - Loopback + Silent: i frame del PC tornano indietro senza toccare il bus
- **"Send once":** disattiva la ritrasmissione automatica.
- **Filtro ID / Mask ID:** un frame passa se `(id & mask) == (filter & mask)` ed è del tipo (standard/esteso) impostato. Con mask = 0 passa tutto.

### SLCAN / Lawicel (ASCII)

| Comandi | Descrizione |
|---|---|
| `S0`–`S9` | bitrate 10k, 20k, 50k, 100k, 125k, 250k, 500k, 800k, 1M, 83.3k |
| `sxxyy` | BTR0/BTR1 SJA1000 (oscillatore 16 MHz) |
| `O` / `L` / `C` | apre normale / apre in solo ascolto / chiude |
| `t` `T` `r` `R` | invio frame standard/esteso, dati/remote |
| `F` | flag di stato |
| `V` / `v` / `N` | versione / versione / numero di serie |
| `Z0` / `Z1` | timestamp in millisecondi (0–59999), salvato in flash |
| `X0` / `X1` | risposta `CR` oppure `z`/`Z` dopo un invio, salvato in flash |
| `Mxxxxxxxx` / `mxxxxxxxx` / `W0` / `W1` | filtro hardware SJA1000 |
| `M0` / `M1`, `A0` / `A1` | dialetto CANable: modalità silent, ritrasmissione automatica |

- `O` senza un `S` precedente apre all'ultimo bitrate usato (500 kbit/s di default).
- `S`, `s`, `Z`, `X` vengono salvati subito se il canale è chiuso. Se il canale è aperto, `Z` e `X` vengono salvati al successivo `C` (le scritture in flash bloccano per qualche millisecondo la ricezione CAN).

### Riconoscimento automatico del protocollo

- Frame binari (`0xAA …`) → modalità Seeed. Il canale si apre con le impostazioni salvate.
- Comando SLCAN di apertura (`C`, `S`, `O`, `V`, …) → modalità SLCAN. Il canale resta chiuso finché il PC non invia `O` o `L`.

L'ultimo protocollo usato viene ricordato all'accensione.

## Test al banco

Lo script [tools/test_adapter.py](tools/test_adapter.py) verifica l'adattatore senza bus CAN: usa la modalità loopback, la richiesta di stato e i comandi SLCAN.

```bash
pip install pyserial
```

```bash
python tools/test_adapter.py COM5
```

Alla fine riporta l'adattatore in modalità Seeed, 500 kbit/s, normal.

### Benchmark USB

Lo script [tools/bench.py](tools/bench.py) misura la velocità del collegamento USB senza bus CAN. Mette l'adattatore in modalità "Loop back + silent": il firmware rimanda indietro ogni frame senza toccare il bus. Ogni frame contiene un numero di sequenza, così lo script rileva frame persi, fuori ordine o corrotti.

```bash
python tools/bench.py COM5
```

```bash
python tools/bench.py COM5 --fixed --seconds 30
```

- `--fixed` usa i frame fissi a 20 byte (formato più pesante); il default sono i frame variabili da 13 byte.
- `--rate N` limita l'invio a N frame al secondo, per vedere a quale velocità iniziano eventuali perdite.
- `--bus --speed 500` trasmette davvero sui fili CAN a 500 kbit/s, in modalità Loopback: il controller riceve i propri frame attraverso il transceiver, senza bisogno di ACK. Il PC invia più veloce di quanto il bus possa portare, come durante il download di un file con ISO-TP e STmin = 0: l'adattatore deve frenare il PC senza perdere frame, quindi il TX misurato scende alla velocità del bus e i frame persi restano 0. **Prima scollega l'adattatore da qualunque bus reale** (veicolo, macchina): i frame di prova (ID 0x123) escono sui fili. La Unit CAN deve restare collegata al CoreS3.
- Riferimento: un bus a 1 Mbit/s completamente carico porta circa 8000 frame/s (frame da 8 byte). Il risultato deve stare sopra questo valore con 0 frame persi.
- Alla fine l'adattatore torna in modalità Seeed, 500 kbit/s, normal.

## Risoluzione problemi

- **La scheda si riavvia quando un programma apre la porta.** La porta USB nativa dell'ESP32-S3 resetta il chip se il PC imposta RTS=1 con DTR=0. pyserial/python-can non lo fanno. Se un programma lo fa, usa l'ambiente alternativo `cores3se-tinyusb` (vedi sotto).
- **Nessun frame ricevuto.**
  - Controlla il bitrate.
  - Controlla la terminazione a 120 Ω.
  - Controlla che CAN_H e CAN_L non siano invertiti.
  - Controlla che il bus abbia almeno un altro nodo che dia l'ACK. In modalità Normal, con la ritrasmissione automatica attiva ("Send once" disattivato, oppure SLCAN senza `A0`), un frame senza ACK viene ritrasmesso all'infinito e il contatore TEC sale fino a error passive. I frame successivi restano in coda e, se la coda resta piena, vengono scartati.
- **Bus-off.** L'adattatore si recupera da solo e riparte (`CAN_AUTO_BUS_OFF_RECOVERY` in [include/config.h](include/config.h)).
- **Il software Qt "USBCANV2.x" mostra lo stato del bus sbagliato.** Imposta `SEEED_STATUS_LAYOUT 1` in [include/config.h](include/config.h).

### Frame persi

Lo schermo (riga `Lost RX … TX …`) e la pagina web (sezione Stato) dicono dove si perdono i frame. I contatori si azzerano con **Reset**.

| Contatore | Dove si perde il frame | Cosa fare |
|---|---|---|
| RX **HW** (web: hw) | FIFO hardware del controller CAN: l'interrupt è arrivato tardi. Conta gli eventi; ognuno perde alcuni frame | non salvare impostazioni durante il traffico (la scrittura in flash ferma entrambi i core); controllare che la riga **Core CAN** della pagina web sia verde |
| RX **DRV** (web: driver) | coda del driver CAN (256 frame): il task CAN non ha fatto in tempo | come sopra: il task CAN ha un core tutto per sé, quindi resta solo la scrittura in flash |
| RX **BUF** (web: coda) | coda verso il PC (16384 frame in PSRAM, circa 2 s a 1 Mbit/s pieno): il PC legge più lentamente di quanto arriva dal bus | il programma sul PC è troppo lento; usare il formato variabile invece dei frame fissi a 20 byte |
| RX **PC** (web: PC) | il PC non ha letto niente per 1 secondo (porta chiusa o programma bloccato): la coda viene svuotata | normale se il programma era chiuso |
| TX rifiutati | frame del PC che non sono entrati nella coda di trasmissione: il bus non accettava frame da 300 ms (nessun ACK, bus-off) | controllare cablaggio, terminazione e bitrate |
| TX bus | trasmissioni fallite sul bus ("Send once" attivo) o frame scartati durante il bus-off | |

- La riga **Coda verso PC (picco)** sulla pagina web mostra quanto si è riempita la coda: se si avvicina alla capacità, il PC sta per perdere frame.
- **PC → CAN (download di file, flash di centraline):** se il PC invia più frame di quanti il bus possa trasmettere, l'adattatore smette di leggere dalla USB e il PC viene frenato (la scrittura sulla COM attende). Nessun frame viene scartato finché il bus li accetta. Questo vale per l'ambiente `cores3se-ch340`, che ha controllo di flusso USB vero. Negli ambienti `cores3se` e `cores3se-tinyusb` la porta USB scarta i byte quando il buffer è pieno, quindi con flussi continui più veloci del bus si perdono frame (contati come TX rifiutati): per questi trasferimenti usa l'ambiente CH340.
- Se i contatori dell'adattatore restano a 0 ma il programma sul PC perde comunque frame, la perdita avviene sul PC: il driver della COM ha un buffer limitato e il programma deve leggere di continuo.

### Ambiente alternativo TinyUSB

```bash
pio run -e cores3se-tinyusb -t upload
```

- La porta non viene resettata dai normali cambi di DTR/RTS. Windows la elenca comunque come "Dispositivo seriale USB (COMx)"; il nome "USB-CAN Adapter" compare nei dettagli del dispositivo.
- Attenzione: impostare **1200 baud**, oppure la sequenza DTR/RTS usata da esptool, riavvia la scheda in download mode. È il meccanismo con cui PlatformIO carica il firmware ("1200 baud touch"). Non scegliere 1200 baud nei programmi CAN.
- Se il firmware non risponde, entra in download mode con il tasto reset.
- Il throughput verso il PC è inferiore a quello dell'ambiente predefinito (FIFO TinyUSB da 64 byte): va bene per carichi del bus medi.
- Nessun controllo di flusso USB dal PC verso il CAN: per inviare grandi quantità di frame usa l'ambiente CH340 (vedi [Frame persi](#frame-persi)).

## Ambiente CH340: riconosciuto come "USB-SERIAL CH340"

L'ambiente `cores3se-ch340` fa presentare il CoreS3 SE come un convertitore **WCH CH340** (VID 1A86, PID 7523), lo stesso chip dell'adattatore Seeed originale. Windows gli assegna il driver WCH **CH341SER** e in Gestione dispositivi compare **"USB-SERIAL CH340 (COMx)"**. Su Linux si lega al driver `ch341` (`/dev/ttyUSB0`). Il protocollo CAN (Seeed e SLCAN) e lo schermo funzionano come negli altri ambienti.

- **Driver:** se il PC ha già usato un adattatore CH340 il driver è presente; altrimenti Windows Update lo installa al primo collegamento. In alternativa si scarica CH341SER.EXE dal sito WCH.
- **Primo caricamento:** il CoreS3 deve ancora girare con il firmware standard (o essere in download mode). Carica dalla sua porta USB normale:

```bash
pio run -e cores3se-ch340 -t upload
```

- **Caricamenti successivi:** stesso comando. PlatformIO apre la porta CH340 a 1200 baud e abbassa DTR; il firmware si riavvia nel bootloader della ROM, che compare per qualche secondo come nuova porta COM (USB JTAG/serial, 303A:1001). PlatformIO carica lì e la scheda torna a presentarsi come CH340.
- **Se il caricamento non parte** (firmware bloccato, oppure il driver non invia il 1200 baud): metti la scheda in download mode con il tasto reset, come descritto in [Compilare e caricare](#compilare-e-caricare).
- **Non usare 1200 baud nei programmi CAN:** aprire la porta a 1200 baud e poi chiuderla riavvia la scheda nel bootloader. Il software Seeed e python-can usano 2.000.000 baud, quindi non c'è rischio.
- **Monitor seriale:** la porta da aprire nei programmi CAN è la COM "USB-SERIAL CH340", non quella che compare durante il caricamento.
- **Uso personale o di laboratorio:** il VID 0x1A86 appartiene a WCH. Va bene per un banco di prova, ma un prodotto da distribuire o vendere deve usare un VID/PID proprio.
- **Prestazioni:** non c'è un UART in mezzo, quindi il limite non è il baud rate (il CH340 vero si ferma a 2 Mbaud, circa 200 KB/s) ma l'USB full-speed. I frame verso il PC partono a blocchi in trasferimenti fino a 1 KB, con un buffer di 16 KB (`HOST_TX_BUFFER_SIZE` in [platformio.ini](platformio.ini)). Per provare pacchetti USB da 64 byte invece dei 32 del chip originale, togli il commento a `-DCH340_BULK_MPS=64`. È sperimentale: il driver Windows è stato verificato solo con 32.
- **Controllo di flusso:** quando la coda di trasmissione CAN è piena, la porta smette di accettare dati dal PC (NAK USB) invece di scartare frame.
- **Misurare il throughput:** vedi [Benchmark USB](#benchmark-usb); `--bus` verifica il controllo di flusso con il bus vero.
- **Non verificato su hardware:** descrittori e risposte sono copiati da un CH340 reale e dai driver Windows/Linux. Se Windows mostra errori all'apertura della porta, ricompila con `-DCH340_STALL_REG2C_READ=0` e poi, se serve, con `-DCH340_CHIP_VERSION=0x30` (in `build_flags` di `[env:cores3se-ch340]`).

## Core del processore

L'ESP32-S3 ha due core. Il firmware li divide così:

| Core | Cosa gira |
|---|---|
| **1** | solo il **task CAN** (`can`) e l'**interrupt del controller CAN** (TWAI). Ci sono anche due task di FreeRTOS che non fanno lavoro utile: `IDLE1` gira quando il core è libero, `ipc1` serve a fermare il core durante le scritture in flash |
| **0** | tutto il resto: USB (`usbd`), ponte USB ↔ CAN (`adapter`), schermo e touch (`loopTask`), WiFi e pagina web (`portal`, `wifi`, `tiT`, `arduino_events`), timer e task di sistema di ESP-IDF |

- Il CAN usa il core 1 e non lo 0 perché i task di sistema di ESP-IDF (WiFi, lwIP, esp_timer) sono fissati sul core 0 nel framework precompilato e non si possono spostare.
- La regola vale per ogni task, anche per quelli creati da framework e librerie. Tutte le creazioni di task passano da [src/cpu_cores.cpp](src/cpu_cores.cpp) (opzione `-Wl,--wrap` in `platformio.ini`), che manda sul core 0 tutto ciò che non è il task CAN. In ESP-IDF 4.4 un task non può cambiare core dopo la creazione.
- Il driver CAN viene installato dal task CAN, quindi anche il suo interrupt finisce sul core 1. Tutti gli altri interrupt (USB, WiFi, schermo, touch) vengono installati da task del core 0 e restano lì.
- **Verifica sul dispositivo:** nella pagina web, sezione Stato, la riga **Core CAN** mostra `core 1 riservato` in verde se sul core 1 ci sono solo il task CAN, il suo interrupt e i task del sistema operativo. Altrimenti è rossa ed elenca cosa ha trovato in più. I dati vengono letti dal sistema in funzione: core di ogni task da FreeRTOS, interrupt instradati al core 1 dalla matrice degli interrupt. **Task per core** mostra l'elenco completo con le priorità. Con il canale CAN chiuso l'interrupt non è installato e la riga lo segnala.
- **Cosa resta:** una scrittura in flash ferma entrambi i core per qualche millisecondo, perché nel framework precompilato l'interrupt CAN non è in IRAM. Succede con **Salva** dalla pagina web, e forse alla prima accensione del WiFi dopo un caricamento del firmware (calibrazione radio). Durante una cattura non salvare impostazioni.

## Struttura del progetto

| File | Contenuto |
|---|---|
| [src/main.cpp](src/main.cpp) | avvio, M5Unified, silenziamento dei log sulla porta COM |
| [src/adapter.cpp](src/adapter.cpp) | ponte USB ↔ CAN, riconoscimento protocollo, comandi SLCAN |
| [src/frame_log.cpp](src/frame_log.cpp) | storico dei frame in PSRAM (pagina sniffer, frame in tempo reale sulla pagina web) |
| [src/seeed_protocol.cpp](src/seeed_protocol.cpp) | parser ed encoder del protocollo Seeed |
| [src/slcan_protocol.cpp](src/slcan_protocol.cpp) | parser ed encoder SLCAN |
| [src/can_bus.cpp](src/can_bus.cpp) | driver TWAI: un solo task possiede il controller (niente race su install/uninstall) |
| [src/can_timing.cpp](src/can_timing.cpp) | tabelle di bit timing e conversioni |
| [src/cpu_cores.cpp](src/cpu_cores.cpp) | core 1 riservato al CAN: posizionamento di tutti i task e verifica di task e interrupt per core |
| [src/settings.cpp](src/settings.cpp) | salvataggio impostazioni in NVS |
| [src/host_port.cpp](src/host_port.cpp) | porta USB non bloccante (HWCDC, TinyUSB CDC o CH340) |
| [src/ch340_usb.c](src/ch340_usb.c) | emulazione USB del chip WCH CH340 (ambiente `cores3se-ch340`) |
| [src/ui.cpp](src/ui.cpp) | schermo, barra dei tasti, pagina sniffer, QR code |
| [src/wifi_portal.cpp](src/wifi_portal.cpp) | access point WiFi, portale captive, API della pagina web |
| [src/web_page.h](src/web_page.h) | pagina web di configurazione |
| [include/config.h](include/config.h) | pin, code, opzioni |

## Limiti noti

- Solo CAN classico (2.0A/2.0B), niente CAN FD: il controller TWAI dell'ESP32-S3 non lo supporta.
- Alcuni dettagli del protocollo Seeed non sono documentati dal produttore e sono stati ricostruiti dai suoi programmi:
  - layout della risposta di stato
  - comandi 0x03/0x13, 0x10/0x11
- In modalità Loopback l'ESP32-S3 riceve anche i frame del bus, mentre lo STM32 dell'originale li ignora.
