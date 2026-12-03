# Inter Loki - Firmware

Controlador de 4 relés via Ethernet (ESP32 DevKitC-32E + LAN8720, ou
WT32-ETH01 com LAN8720 integrado) ou Wi-Fi.
Comandos em tempo real por WebSocket (JSON), iguais nas duas interfaces.
Página web de manutenção para status, configuração de rede e gravação de
firmware.

## Ethernet ou Wi-Fi

Só uma interface fica ativa, escolhida na configuração de rede (`net_mode`:
`"eth"` ou `"wifi"`). O padrão é Ethernet (`USE_WIFI` no `config.h`).

- A última rede Wi-Fi (SSID e senha) fica salva na flash (NVS). O módulo
  reconecta sozinho ao ligar e se a rede cair (nova tentativa a cada 30 s,
  `WIFI_RETRY_MS`).
- DHCP ou IP fixo vale para a interface escolhida.
- WebSocket (`ws://<ip>:81`), página web, API HTTP e OTA funcionam igual nas
  duas interfaces.
- A senha do Wi-Fi nunca é devolvida pela API. Em `config_set`, sem
  `wifi_password` a senha salva é mantida, a não ser que o SSID mude (rede nova
  sem senha = rede aberta).

## ID do dispositivo

`device_id` identifica o módulo e é enviado em `hello`, `pong` e `status`.
Definido manualmente pela página web, pela serial (`config_set`) ou pelo
programa do PC. Padrão: `DEVICE_ID` do `config.h` ou, se vazio,
`loki-` + final do MAC (ex.: `loki-a1b2c3`). Letras, números, `-`, `_` e `.`,
até 32 caracteres.

## Placas e pinos

O mesmo firmware roda em duas placas. A placa é detectada no boot
(`src/board.cpp`) e informada na serial (`[PLACA] ...`) e no campo `board`
de `hello` e `status` (`"devkit"` ou `"wt32-eth01"`).

Detecção: no WT32-ETH01 o oscilador de 50 MHz do LAN8720 só liga com o
GPIO16 em HIGH, e o clock entra no GPIO0. O firmware lê o GPIO0 com GPIO16 em
LOW e depois em HIGH: clock só com HIGH = WT32-ETH01; qualquer outro caso =
DevKit. Para fixar a placa sem detecção, use em `build_flags`:
`-DBOARD_FORCE=1` (DevKit) ou `-DBOARD_FORCE=2` (WT32-ETH01).

| Função                    | DevKit + LAN8720 (pág. 1/2) | WT32-ETH01 (pág. 3) |
|---------------------------|-----------------------------|---------------------|
| Relés (ativos em LOW)     | R1-R4: 15, 2, 4, 14         | só R1: 4            |
| Chave LIGA (CHAVE_AUTO)   | 13                          | 36 (sem pull-up interno) |
| Chave PULSA (CHAVE_PULSO) | 17                          | EN (reset por hardware, sem leitura no firmware) |
| LED verde (rede)          | 32                          | 14                  |
| LED vermelho (automático) | 33                          | 15                  |
| LAN8720 (RMII)            | 0 (clock), 16 (power), 18, 19, 21, 22, 23, 25, 26, 27 | interno, mesmos pinos |

No WT32-ETH01 o firmware usa só um relé (R1, GPIO4): `relays` em `state`/
`status` tem 1 item e comandos para relé 2-4 são recusados. Os outros pinos do
diagrama não servem: GPIO35 só tem entrada, e GPIO2/GPIO12 são de strapping
(GPIO12 em alto no boot seleciona flash de 1,8 V e a placa não inicia).

GPIO36 (chave LIGA no WT32-ETH01) não tem pull-up interno: precisa de pull-up
externo para 3V3 (1k-2,2k). A chave PULSA vai direto no EN; `switch_pulse`
fica sempre `false` nessa placa.

## Chave seletora e LEDs

| Posição | Modo        | Efeito |
|---------|-------------|--------|
| LIGA    | automático  | Relés comandados pela rede. LED vermelho aceso. |
| DESLIGA | manual      | Todos os relés desligados. Comandos de relé pela rede respondem `"modo manual"`. |
| PULSA   | -           | Reinicia a ESP32 (relés desligados antes). Só ao acionar: chave já em PULSA no boot não reinicia. |

LED verde: apagado = sem cabo (Ethernet) ou fora do Wi-Fi; piscando rápido
(400 ms) = aguardando IP; aceso fixo = conectado pela Ethernet; piscando lento
(1 s aceso / 1 s apagado) = conectado pelo Wi-Fi.
Pisca rápido a cada comando recebido.

## Primeira instalação

1. Grave pela USB: `pio run -t upload`.
2. Ligue o cabo de rede. Sem configuração salva, o módulo usa DHCP e os
   padrões de `include/config.h` (token `troque-este-token`).
3. Descubra o IP (roteador ou monitor serial: `pio device monitor`).
4. Abra `http://<ip>/`, informe o token e, em **Rede**, configure IP fixo,
   hostname, ID e um novo token. **Salvar e reiniciar** grava na flash.

Para usar Wi-Fi sem rede cabeada: conecte pela USB, abra o programa do PC
(`interface/`), aba **Rede** > **Wi-Fi** > **Procurar redes**, escolha a rede,
informe a senha e **Salvar e reiniciar**. Ou pela serial:
`{"cmd":"config_set","net_mode":"wifi","wifi_ssid":"MinhaRede","wifi_password":"senha123"}`.

A partir daí o módulo sobe sempre com essa configuração ao ser energizado,
sem precisar de computador.

## Página de manutenção (`http://<ip>/`)

- **Status**: modo (automático/manual), chave PULSA, versão, IP, link, relés.
- **Rede**: Ethernet ou Wi-Fi (procurar redes, SSID, senha), DHCP ou IP
  fixo, gateway, máscara, DNS, hostname, ID do dispositivo e token.
  Salvo na NVS; reinicia para aplicar.
- **Gravar firmware**: envie o `.bin` gerado por `pio run`
  (`.pio/build/esp32dev/firmware.bin`). Os relés são desligados durante a
  gravação e o módulo reinicia sozinho. Se a gravação falhar, o firmware
  anterior continua rodando.
- **Reiniciar**.

## Programa do PC pela USB (`interface/`)

```sh
pip install -r interface/requirements.txt
python interface/inter_loki.py
```

Escolha a porta da ESP32 e clique **Conectar**. Abas:

- **Painel**: modo (AUTOMÁTICO/MANUAL), chave PULSA, rede, versão, uptime e
  os 4 relés (ligar, desligar, inverter, pulso, todos). Atualiza a cada 2 s.
  Os botões de relé ficam desabilitados no modo manual.
- **Rede**: lê e grava a configuração de rede (Ethernet ou Wi-Fi com busca
  de redes, DHCP/IP fixo, hostname, ID do dispositivo, token), restaura os
  padrões, reinicia. Mostra o endereço da página web.
- **Monitor serial**: tudo que a ESP32 escreve e envio manual de comandos.
- **Firmware**: compila e grava pela USB com o PlatformIO
  (`pio run -t upload`). A configuração de rede salva é mantida.

`python interface/gerar_exe.py` gera `interface/Inter Loki.exe` (precisa de
`pyinstaller` e `pillow`). O `.exe` deve ficar em `Firmware/interface/` para
achar o projeto na gravação do firmware.

## Protocolo serial (USB, 115200 baud)

Uma linha JSON por mensagem, nos dois sentidos. Aceita os mesmos comandos do
WebSocket (ver "Acionamento dos relés") e mais os de manutenção, só pela USB:

| Comando | Efeito |
|---------|--------|
| `{"cmd":"config_get"}` | Responde `{"type":"config","net_mode":"eth","wifi_ssid":...,"wifi_has_password":...,"device_id":...,"static_ip":...,"ip":...,"gateway":...,"subnet":...,"dns":...,"hostname":...}` (sem token e sem senha) |
| `{"cmd":"config_set","net_mode":"eth","static_ip":true,"ip":"192.168.1.50","gateway":"192.168.1.1","subnet":"255.255.255.0","dns":"192.168.1.1","hostname":"inter-loki","device_id":"loki-01","token":"novo-token"}` | Grava e reinicia. Campos ausentes mantêm o valor salvo. Com `"static_ip":false` os campos de IP não são exigidos. |
| `{"cmd":"config_set","net_mode":"wifi","wifi_ssid":"MinhaRede","wifi_password":"senha123"}` | Passa para Wi-Fi e reinicia. `wifi_password`: 8 a 64 caracteres; omita para manter a salva. |
| `{"cmd":"wifi_scan"}` | Procura redes Wi-Fi (funciona nos dois modos). Responde `{"type":"wifi_scan","networks":[{"ssid":"MinhaRede","rssi":-55,"secure":true}]}` |
| `{"cmd":"config_reset"}` | Apaga a configuração salva (inclusive a rede Wi-Fi) e reinicia com os padrões do `config.h`. |
| `{"cmd":"restart"}` | Reinicia. |

A ESP32 também envia sozinha pela serial:

```json
{"type":"state","mode":"auto","switch_pulse":false,"relays":[true,false,false,false]}
{"type":"net","net_mode":"eth","eth_ok":true,"phy_addr":1,"mac":"...","static_ip":false,"link":true,
 "link_mbps":100,"ip":"172.29.10.80","subnet":"255.255.255.0","gateway":"172.29.10.1","dns":"172.29.20.52"}
{"type":"net","net_mode":"wifi","link":true,"ip":"192.168.1.60","link_mbps":0,"ssid":"MinhaRede","rssi":-55,...}
```

No boot e a cada IP recebido a serial também mostra, em texto:

```
[ETH] DHCP: IP 172.29.10.80  mascara 255.255.255.0  gateway 172.29.10.1  DNS 172.29.20.52
[ETH] MAC 08:3A:...  100 Mbps full  PHY 1
```

Linhas de log começam com `[` (ex.: `[ETH] link ok`, `[WIFI] IP ...`) e não
são JSON.

Comandos em texto simples, para um terminal serial comum:

| Comando      | Efeito |
|--------------|--------|
| `rede`       | Mostra a configuração salva e a rede em uso (IP, máscara, gateway, DNS, MAC, PHY). |
| `reset-rede` | Apaga a configuração salva e reinicia com os padrões do `config.h`. |

Use se esquecer o token ou gravar um IP fixo errado.

## API HTTP

Autenticação: header `Authorization: Bearer <token>` ou `?token=<token>`.

| Método | Rota          | Descrição |
|--------|---------------|-----------|
| GET    | `/`           | Página de manutenção (sem token). |
| GET    | `/status`     | Status do firmware. |
| GET    | `/api/config` | Configuração de rede salva (sem o token). |
| POST   | `/api/config` | Grava configuração e reinicia. |
| POST   | `/api/update` | Grava firmware (`multipart/form-data`) e reinicia. |
| POST   | `/api/restart`| Reinicia. |
| POST   | `/api/wifi/scan` | Inicia busca de redes Wi-Fi. |
| GET    | `/api/wifi/scan` | `{"running":false,"networks":[...]}`: última busca (repita até `running` = false). |

Exemplos:

```sh
curl -H "Authorization: Bearer SEU_TOKEN" http://192.168.1.50/status

curl -X POST -H "Authorization: Bearer SEU_TOKEN" -H "Content-Type: application/json" \
  -d '{"static_ip":true,"ip":"192.168.1.50","gateway":"192.168.1.1","subnet":"255.255.255.0","dns":"192.168.1.1","hostname":"inter-loki"}' \
  http://192.168.1.50/api/config

curl -H "Authorization: Bearer SEU_TOKEN" -F "firmware=@.pio/build/esp32dev/firmware.bin" \
  http://192.168.1.50/api/update
```

Resposta de `/status`:

```json
{
  "device": "inter-loki", "device_id": "loki-01", "version": "1.3.0",
  "mode": "auto", "switch_pulse": false,
  "eth_ok": true, "phy_addr": 1, "mac": "...", "net_mode": "eth", "static_ip": true,
  "ip": "192.168.1.50", "subnet": "255.255.255.0", "gateway": "192.168.1.1", "dns": "192.168.1.1",
  "link": true, "link_mbps": 100, "uptime_s": 3600,
  "clients": 1, "heap": 180000,
  "relays": [true, false, false, false]
}
```

`mode`: `"auto"` (chave em LIGA) ou `"manual"` (chave fora de LIGA).
No Wi-Fi, `/status` também traz `ssid` e `rssi` (dBm); `link_mbps` é 0.

## Acionamento dos relés (WebSocket)

Conexão: `ws://<ip>:81/?token=<token>`. Ao conectar o módulo envia:

```json
{"type":"hello","device":"inter-loki","device_id":"loki-01","version":"1.3.0","mac":"...","net_mode":"wifi","mode":"auto","relays":[false,false,false,false]}
```

Relés numerados de 1 a 4. `id` é opcional e volta na resposta.

| Comando | Mensagem | Observação |
|---------|----------|------------|
| Ligar/desligar | `{"id":1,"cmd":"set","relay":1,"state":true}` | `state`: `true` liga, `false` desliga |
| Inverter | `{"id":2,"cmd":"toggle","relay":2}` | |
| Pulso | `{"id":3,"cmd":"pulse","relay":3,"ms":500}` | Liga e desliga após `ms` (1 a 60000) |
| Todos | `{"id":4,"cmd":"all","state":false}` | |
| Status | `{"id":5,"cmd":"status"}` | Funciona em qualquer modo |
| Ping | `{"id":6,"cmd":"ping"}` | Funciona em qualquer modo |

`set`, `toggle`, `pulse` e `all` só são aceitos no modo automático.

Respostas:

```json
{"type":"ack","id":1,"ok":true}
{"type":"error","id":1,"error":"modo manual"}
{"type":"pong","id":6,"device":"inter-loki","device_id":"loki-01","version":"1.3.0","mode":"auto"}
{"type":"status","id":5,"device":"inter-loki","device_id":"loki-01","version":"1.3.0","mode":"manual","switch_pulse":false,"ip":"192.168.1.50","relays":[false,false,false,false],"...":"..."}
```

Erros possíveis: `json invalido`, `modo manual`, `relay invalido`,
`state ausente`, `ms invalido`, `cmd desconhecido`.

Broadcast para todos os clientes a cada mudança de relé ou de modo:

```json
{"type":"state","mode":"auto","switch_pulse":false,"relays":[true,false,false,false]}
```

## Configuração de compilação (`include/config.h`)

- `FAILSAFE_TIMEOUT_MS`: desliga os relés se nenhum cliente falar nesse
  intervalo (0 = desativado).
- `PULSE_MAX_MS`: duração máxima do pulso.
- `RELAY_ACTIVE_LOW`: polaridade do módulo de relés.
- `ETH_PHY_ADDR_CFG`: primeiro endereço do PHY tentado. Se o LAN8720 não
  responder, o firmware tenta os outros (0 a 3) reiniciando a cada tentativa
  e salva na flash o que funcionar.
- `USE_WIFI`, `WIFI_SSID`, `WIFI_PASSWORD`: interface e rede padrão (até a
  primeira gravação da configuração).
- `WIFI_RETRY_MS`: intervalo entre tentativas de reconectar ao Wi-Fi.
- `DEVICE_ID`: ID padrão (vazio = `loki-` + final do MAC).

## Erro `esp_eth_ioctl(356)` / Ethernet parada

Quer dizer que o driver do LAN8720 não subiu (o `ETH.begin()` falhou). Desde a
v1.2.1 o firmware procura o endereço do PHY sozinho (ver acima). Se mesmo assim
a serial mostrar `LAN8720 nao respondeu em nenhum endereco`, o problema é de
hardware: alimentação do módulo ou clock de 50 MHz (GPIO0, enable no GPIO16).
