# Manual Técnico — microSD SPI no CeloArcade (ESP32 clássico)

Guia de construção, interligação eletrônica, portas/endereços e operação do upgrade
**`openspec/changes/add-micro-sd-support`** (cartão microSD para ROMs + saves `.srm`).

> Escopo desta versão: **somente ESP32 clássico** (DevKit/D1 Mini, ex.: ESP32-D0WDQ6).
> Nos demais chips do README (C3/S3/S2/C6) o firmware compila e roda, mas o SD fica
> desativado e o armazenamento continua no LittleFS interno (fallback).

---

## 1. Materiais

| Item | Descrição |
|---|---|
| Placa | ESP32 clássico DevKit 4 MB (CP2102 ou CH340) |
| Módulo A (referência) | **MH-SD Card Module**, 8 pinos, regulador AMS1117 3,3 V |
| Módulo B (alternativo) | Módulo microSD 6 pinos com AMS1117 + 74HC4050 |
| Cartão | microSD **FAT32 até 32 GB** (recomendado 8–32 GB, classe 4+) |
| Cabos | Jumpers macho–fêmea (≥7) e protoboard (opcional) |
| Fonte | USB do PC **direto** (sem hub) **ou** carregador 5 V/2 A — ver §3.3 |
| Ferramenta | Multímetro (medições da §4) |

## 2. Visão geral elétrica

```
                        ESP32 clássico (DevKit)          Módulo microSD
  ┌───────────────────────────────────────────┐    ┌────────────────────────┐
  │ 5V ───────────────────────────────────────┼────┤ VCC(5V)                │
  │ GND ──────────────────────────────────────┼────┤ GND                    │
  │ GPIO18 (VSPI SCK) ────────────────────────┼────┤ CLK / SCK              │
  │ GPIO23 (VSPI MOSI) ───────────────────────┼────┤ MOSI / SI              │
  │ GPIO19 (VSPI MISO) ───────────────────────┼────┤ MISO / SO              │
  │ GPIO5  (CS) ──────────────────────────────┼────┤ CS                     │
  │ GPIO2  LED_BUILTIN (status, não mexer)    │    │ AMS1117 → 3,3 V → cartão│
  │ GPIO0  BOOT (reset Wi-Fi 3 s, não mexer)  │    └────────────────────────┘
  └───────────────────────────────────────────┘
        SPI 8 MHz (SD.begin hurry) · FAT32 · pastas /roms e /saves
```

O barramento é o **VSPI por hardware** do ESP32 (`SPIClass` padrão da variante
`esp32`: SCK=18, MISO=19, MOSI=23) com **CS=GPIO5** informado no `SD.begin(5, …)`.
Velocidade configurada no firmware: **8 MHz** — suficiente, porque o gargalo real é o
Wi-Fi/HTTP em chunks de 2 KB ao servir a ROM.

## 3. Regras de ouro (segurança elétrica)

### 3.1 Tensão dos sinais

- Os GPIOs do ESP32 são **3,3 V e não toleram 5 V**. Por sorte, o host aqui já é 3,3 V:
  MOSI/SCK/CS saem em 3,3 V e o MISO do cartão também é 3,3 V. **Nenhum level shifter
  é necessário** no módulo A.
- O 74HC4050 do módulo B é um buffer **unidirecional** pensado para hosts 5 V
  (Arduino Uno etc.). Alimentado em 3,3 V pelo AMS1117, ele apenas retransmite os
  3,3 V do ESP32. Funciona, mas **meça antes** (§4.2): algumas variantes alimentam o
  buffer com 5 V e devolveriam 5 V ao cartão.

### 3.2 Alimentação do módulo — o erro clássico

- Ligue o pino **5 V/VCC do módulo no pino 5V do DevKit** (trilha USB).
- **Nunca** alimente o `VCC` do módulo pelo pino `3V3` do ESP32: o AMS1117 tem
  *dropout* de ~1,1–1,3 V; 3,3 V de entrada virariam ~2,1 V no cartão → falha/brownout.
- No **módulo A**, o pino `3V3` é **saída** do regulador: deixe-o **desconectado**.
  Nunca aplique 5 V nesse pino e nunca ligue 5 V e 3V3 do módulo ao mesmo tempo.
- Os 2 pinos GND do módulo A são equivalentes (conveniência de protoboard).

### 3.3 Fonte

ESP32 com Wi-Fi + cartão lendo/escrevendo tem picos de corrente. Hub USB **sem fonte**
já causou loop de brownout nesta placa (USB some/volta a cada ~1 s, com o firmware
parando logo após montar o filesystem). Use **porta USB direta do PC** ou **carregador
5 V/2 A**. Hub só com fonte própria de ≥2 A.

### 3.4 GPIO5 (CS) é pino de strapping

Não segure o GPIO5 em nível baixo durante o reset (o módulo em repouso mantém CS alto
via pull-up interno da placa do módulo). Não conecte nada que force CS baixo ao ligar.

## 4. Identificação dos módulos (antes de ligar no ESP32)

### 4.1 Módulo A — MH-SD (8 pinos)

1. Alimente **somente** o pino `5V` (5,0 V) e um `GND`, sem o cartão ou com cartão — tanto faz.
2. Meça o pino `3V3` contra GND: deve ler **~3,3 V** (é a saída do AMS1117). Se ler ~5 V,
   a placa é diferente do esperado — **não conecte** ao ESP32 e revise o módulo.
3. Desligue tudo antes de montar jumpers.

### 4.2 Módulo B — 6 pinos (AMS1117 + 74HC4050)

1. Alimente o `VCC` com 5,0 V e `GND`.
2. Com um jumper, aplique 3,3 V em `SCK` (ou `SI`) e meça do outro lado, no contato do
   cartão/pino correspondente: deve ler **~3,3 V**. Se ler ~5 V, o buffer dessa variante
   é alimentado em 5 V — **não use neste projeto** (use o módulo A).

## 5. Fiação final

### 5.1 Módulo A — MH-SD (referência)

| ESP32 (DevKit) | Módulo A | Função |
|---|---|---|
| 5V | 5V (VCC) | Alimentação do AMS1117 |
| GND | GND | Terra |
| GPIO18 | CLK | SPI clock |
| GPIO23 | MOSI | Dados ESP → cartão |
| GPIO19 | MISO | Dados cartão → ESP |
| GPIO5 | CS | Chip select |
| — | 3V3 | **Não conectar** (saída do regulador) |

### 5.2 Módulo B — 6 pinos (alternativo)

| ESP32 (DevKit) | Módulo B | Função |
|---|---|---|
| 5V | VCC | Alimentação do AMS1117 |
| GND | GND | Terra |
| GPIO18 | SCK | SPI clock (= CLK) |
| GPIO23 | SI | Dados ESP → cartão (= MOSI) |
| GPIO19 | SO | Dados cartão → ESP (= MISO) |
| GPIO5 | CS | Chip select |

O firmware é idêntico para os dois módulos — só muda o nome impresso nos pinos.

## 6. Cartão microSD: formato e estrutura

1. Formate no PC como **FAT32** (macOS: Utilitário de Discos → MS-DOS FAT; Windows:
   formatação padrão até 32 GB). **Não formatar pela web** — o firmware nunca formata.
2. Estrutura criada automaticamente pelo firmware ao montar (não precisa criar na mão):

```
Cartão (raiz FAT32)
├── roms/     ← .nes / .sfc / .smc (e .gz opcionais, como os uploads atuais)
└── saves/    ← <rom>.srm gerados automaticamente (ex.: zelda.nes.srm)
```

3. Você também pode arrastar ROMs para `/roms` com o cartão no leitor do PC — elas
   aparecem na TV na próxima listagem. ROMs enviadas pela interface vão para o cartão
   quando ele está montado.

## 7. Firmware: compilação e gravação

Ambiente de referência usado na validação: **PlatformIO 6.1/6.2 + espressif32 6.2.0**
(framework arduino-esp32 2.0.8). Estrutura mínima (o `src/main.cpp` é o
`CeloArcade.ino` e o `web_assets.h` acompanha):

```ini
# platformio.ini (ajuste upload_port para a sua porta, ver §8)
[env:esp32dev]
platform = espressif32
board = esp32dev
framework = arduino
board_build.partitions = partitions.csv
monitor_speed = 115200
upload_speed = 460800
upload_port = /dev/cu.usbserial-0001
```

```bash
pio run                 # compila (esperado: Flash ≈76% da partição de app)
pio run -t upload       # grava bootloader + partições + app (hash conferido)
pio device monitor -b 115200   # log serial: "[SD] microSD montado..." ou fallback
```

Verificação rápida da placa/porta com o esptool do PlatformIO
(`~/.platformio/packages/tool-esptoolpy/esptool.py`):

```bash
python3 esptool.py --port /dev/cu.usbserial-0001 chip_id   # ESP32-D0WDQ6, MAC...
python3 esptool.py --port /dev/cu.usbserial-0001 flash_id  # Detected flash size: 4MB
```

Se editar `web/*.html` ou `web/*.js`, regenere o `web_assets.h`:
Windows → `build_assets.ps1`; macOS/Linux → gzip nível 9 (mtime 0) no mesmo formato
(ver `build_assets.ps1` como especificação).

## 8. Portas, endereços e mapa de hardware

### 8.1 Porta serial (USB)

| Sistema | Porta típica | Chip USB | VID:PID | Bauds |
|---|---|---|---|---|
| macOS | `/dev/cu.usbserial-0001` | CP2102 | `10C4:EA60` | upload 460800 · monitor 115200 |
| Linux | `/dev/ttyUSB0` | CP210x/CH340 | — | idem |
| Windows | `COM3`…`COM9` | CP210x/CH340 | — | idem |

### 8.2 Rede/IP (HTTP porta 80)

| Acesso | Endereço |
|---|---|
| AP inicial (sem senha) | SSID `CELOARCADE` → **http://192.168.4.1** (`/wifi` = configuração) |
| Após configurar o Wi-Fi | IP fixo padrão **192.168.1.200** ou **http://celoarcade.local/** (mDNS) |
| Controle (celular) | `/controle`, `/c` |
| Upload ROM pelo celular | `/rom` |
| WebSocket (pads/relay) | `/ws` |

### 8.3 Endpoints HTTP relevantes

| Método/Rota | Função |
|---|---|
| `GET /api/info` | Modo AP/STA, SSID, IP e **`backend` (`sd`/`littlefs`)** |
| `GET /api/roms` | Lista do **backend ativo** + `backend`, `total`, `used`, `free` |
| `POST /api/roms?name=&gz=` | Upload (corpo binário) para o backend ativo |
| `GET /api/roms/file?name=` | Download/stream da ROM (respeita `.gz`) |
| `POST /api/roms/delete?name=` | Apaga ROM do backend ativo |
| `GET /api/saves?name=<rom>` | Lê `<rom>.srm` (404 se não existir) |
| `POST /api/saves?name=<rom>` | Grava `.srm` (máx. **512 KiB**, escrita tmp+rename) |
| `POST /api/saves/delete?name=<rom>` | Apaga o `.srm` |
| `GET /api/scan` · `POST /api/wifi` | Setup de Wi-Fi |

### 8.4 Mapa de memória flash (4 MB — `partitions.csv`, inalterado)

| Partição | Offset | Tamanho | Uso |
|---|---|---|---|
| nvs | `0x9000` | `0x5000` (20 KB) | Preferências (Wi-Fi salvo) |
| otadata | `0xE000` | `0x2000` (8 KB) | OTA/A-B |
| app0 | `0x10000` | `0x170000` (1,44 MB) | Firmware (~76% usado) |
| spiffs (LittleFS) | `0x180000` | `0x280000` (2,5 MB) | Fallback: `/r/` ROMs, `/saves/` saves |

Com SD montado, ROMs/saves vão ao cartão e a partição interna fica como reserva.
O SD é acessado via VFS no mountpoint `/sd` (paths lógicos do firmware: `/roms`, `/saves`).

### 8.5 GPIOs usados

| GPIO | Uso | Observação |
|---|---|---|
| 18 | SD SCK | VSPI clock |
| 23 | SD MOSI | VSPI MOSI |
| 19 | SD MISO | VSPI MISO |
| 5 | SD CS | Também strapping — ver §3.4 |
| 2 | LED onboard | Status (pisca no modo AP) |
| 0 | BOOT | Segurar 3 s = apagar Wi-Fi salvo e voltar ao AP |

## 9. Operação

- **Boot com cartão** → log `[SD] microSD montado: …` + `[FS] Backend ativo: sd`.
  A TV exibe `microSD X,XX GB / Y,YY GB` no medidor de armazenamento.
- **Boot sem cartão (ou inválido)** → backend `littlefs`, comportamento idêntico ao
  original (ROMs em `/r/`, até 2,5 MB; saves em `/saves/` na flash).
- **Inserir o cartão depois** → a próxima listagem de ROMs tenta montar 1×; se montar,
  a lista passa a mostrar as ROMs do cartão (as internas **não são apagadas**, só ficam
  fora da lista enquanto o SD estiver ativo).
- **Saves**: ao abrir um jogo com `.srm`, o progresso é restaurado; durante o jogo o
  save é regravado com debounce (NES) / a cada 5 s e na saída (SNES); sair pelo HOME,
  `START+SELECT` (1 s), celular (`CMD:HOME`) ou fechar a aba dispara o flush final.
  Limites: NES = 8 KB fixos; SNES = até 512 KiB aceitos pelo servidor.
- **Arquivos temporários**: saves `.tmp` são resíduo normal de escrita interrompida —
  o `.srm` válido anterior nunca é tocado até o tmp terminar (rename atômico).

## 10. Troubleshooting

| Sintoma | Causa provável | Ação |
|---|---|---|
| Loop de reboot ~1 s, USB some/volta | Brownout (hub sem fonte / cabo fraco) | Porta USB direta ou carregador 5 V/2 A; cabo curto |
| Log `[SD] nao montado`, backend littlefs | Fiação, CS, alimentação ou formato | Conferir tabela §5; energia pelo pino 5 V (§3.2); cartão FAT32 ≤32 GB; testar outro cartão |
| Cartão monta mas lista vazia | ROMs fora de `/roms` ou extensões erradas | Usar `.nes/.sfc/.smc` na raiz de `/roms` |
| Save não restaurado | Jogo sem battery RAM, ou flush interrompido | Testar com título com save de bateria; sair pelo HOME aguardando ~1 s antes de fechar a aba |
| ROM de SNES **grande** demora a abrir | Normal: download pelo Wi-Fi + leitura SPI | Aguardar; o gargalo é o HTTP, não o cartão |
| ESP32 não grava em modo download | GPIO5/CS forçado baixo, hub fraco | Desligar o módulo para regravar; gravar com fonte direta |

## 11. Checklist final de montagem

- [ ] Medições da §4 feitas nos dois módulos (3,3 V confirmados, 5 V nunca no pino 3V3)
- [ ] Jumpers corretos: 5V→5V, GND→GND, 18→CLK/SCK, 23→MOSI/SI, 19→MISO/SO, 5→CS
- [ ] Cartão FAT32 ≤32 GB formatado no PC, inserido no módulo
- [ ] Fonte direta (sem hub sem fonte) conectada; firmware gravado (§7)
- [ ] Log serial mostra `[FS] Backend ativo: sd`
- [ ] TV lista ROMs do cartão e o medidor mostra a capacidade em GB
- [ ] Jogo NES/SNES com bateria: progresso persiste após sair e relançar

---

*Relacionado: `openspec/changes/add-micro-sd-support/` (proposal, specs, design, tasks) · README §"microSD Expansion".*
