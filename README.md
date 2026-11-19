# Inter Loki - Firmware

Controlador de 4 relés via Ethernet (ESP32 DevKitC-32E + LAN8720).
Comandos em tempo real por WebSocket (JSON). Página web de manutenção para
status, configuração de rede e gravação de firmware.

## Pinos

| Função                    | GPIO |
|---------------------------|------|
| Relés 1-4                 | 15, 2, 4, 14 (ativos em LOW) |
| Chave LIGA (CHAVE_LIGA)   | 13 |
| Chave PULSA (CHAVE_PULSO) | 17 |
| LED verde (rede)          | 32 |
| LED vermelho (automático) | 33 |
| LAN8720 (RMII)            | 0 (clock), 16 (power), 18, 19, 21, 22, 23, 25, 26, 27 |

## Chave seletora e LEDs

| Posição | Modo        | Efeito |
|---------|-------------|--------|
| LIGA    | automático  | Relés comandados pela rede. LED vermelho aceso. |
| DESLIGA | manual      | Todos os relés desligados. Comandos de relé pela rede respondem `"modo manual"`. |
| PULSA   | -           | Lida e reportada (`switch_pulse`). Ação ainda não definida. |

LED verde: apagado = sem cabo; piscando = aguardando IP; aceso = conectado.
Pisca rápido a cada comando recebido.

## Primeira instalação

1. Grave pela USB: `pio run -t upload`.
2. Ligue o cabo de rede. Sem configuração salva, o módulo usa DHCP e os
   padrões de `include/config.h` (token `troque-este-token`).
3. Descubra o IP (roteador ou monitor serial: `pio device monitor`).
4. Abra `http://<ip>/`, informe o token e, em **Rede**, configure IP fixo,
   hostname e um novo token. **Salvar e reiniciar** grava na flash.

A partir daí o módulo sobe sempre com essa configuração ao ser energizado,
sem precisar de computador.

## Página de manutenção (`http://<ip>/`)

- **Status**: modo (automático/manual), chave PULSA, versão, IP, link, relés.
- **Rede**: DHCP ou IP fixo, gateway, máscara, DNS, hostname e token.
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
- **Rede**: lê e grava a configuração de rede (DHCP/IP fixo, hostname,
  token), restaura os padrões, reinicia. Mostra o endereço da página web.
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
| `{"cmd":"config_get"}` | Responde `{"type":"config","static_ip":...,"ip":...,"gateway":...,"subnet":...,"dns":...,"hostname":...}` (sem o token) |
| `{"cmd":"config_set","static_ip":true,"ip":"192.168.1.50","gateway":"192.168.1.1","subnet":"255.255.255.0","dns":"192.168.1.1","hostname":"inter-loki","token":"novo-token"}` | Grava e reinicia. `token` é opcional. Com `"static_ip":false` os campos de IP não são exigidos. |
| `{"cmd":"config_reset"}` | Apaga a configuração salva e reinicia com os padrões do `config.h`. |
| `{"cmd":"restart"}` | Reinicia. |

A ESP32 também envia sozinha pela serial:

```json
{"type":"state","mode":"auto","switch_pulse":false,"relays":[true,false,false,false]}
{"type":"net","eth_ok":true,"phy_addr":1,"mac":"...","static_ip":false,"link":true,"link_mbps":100,
 "ip":"172.29.10.80","subnet":"255.255.255.0","gateway":"172.29.10.1","dns":"172.29.20.52"}
```

No boot e a cada IP recebido a serial também mostra, em texto:

```
[ETH] DHCP: IP 172.29.10.80  mascara 255.255.255.0  gateway 172.29.10.1  DNS 172.29.20.52
[ETH] MAC 08:3A:...  100 Mbps full  PHY 1
```

Linhas de log começam com `[` (ex.: `[ETH] link ok`) e não são JSON.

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
  "device": "inter-loki", "version": "1.2.0",
  "mode": "auto", "switch_pulse": false,
  "eth_ok": true, "phy_addr": 1, "mac": "...", "static_ip": true,
  "ip": "192.168.1.50", "subnet": "255.255.255.0", "gateway": "192.168.1.1", "dns": "192.168.1.1",
  "link": true, "link_mbps": 100, "uptime_s": 3600,
  "clients": 1, "heap": 180000,
  "relays": [true, false, false, false]
}
```

`mode`: `"auto"` (chave em LIGA) ou `"manual"` (chave fora de LIGA).

## Acionamento dos relés (WebSocket)

Conexão: `ws://<ip>:81/?token=<token>`. Ao conectar o módulo envia:

```json
{"type":"hello","device":"inter-loki","version":"1.2.0","mac":"...","mode":"auto","relays":[false,false,false,false]}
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
{"type":"pong","id":6,"device":"inter-loki","version":"1.2.0","mode":"auto"}
{"type":"status","id":5,"device":"inter-loki","version":"1.2.0","mode":"manual","switch_pulse":false,"ip":"192.168.1.50","relays":[false,false,false,false],"...":"..."}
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

## Erro `esp_eth_ioctl(356)` / Ethernet parada

Quer dizer que o driver do LAN8720 não subiu (o `ETH.begin()` falhou). Desde a
v1.2.1 o firmware procura o endereço do PHY sozinho (ver acima). Se mesmo assim
a serial mostrar `LAN8720 nao respondeu em nenhum endereco`, o problema é de
hardware: alimentação do módulo ou clock de 50 MHz (GPIO0, enable no GPIO16).
