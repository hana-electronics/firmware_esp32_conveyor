// Inter Loki - controlador de relés via Ethernet
// ESP32 DevKit + LAN8720 (RMII). Comandos em tempo real via WebSocket (JSON).

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ETH.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <WiFi.h>
#include <Update.h>
#include <Preferences.h>
#include <esp_attr.h>

#include "config.h"
#include "net_config.h"
#include "relays.h"
#include "status_led.h"
#include "web_ui.h"

static WebSocketsServer ws(WS_PORT);
static WebServer        http(HTTP_PORT);

static volatile bool ethLink = false;
static volatile bool ethHasIp = false;
static bool          ethStarted = false;   // driver do LAN8720 subiu (sem ele, nada de ETH.*)
static int8_t        ethPhyAddr = -1;      // endereço em que o LAN8720 respondeu

static bool     authorized[WEBSOCKETS_SERVER_CLIENT_MAX] = {};
static uint8_t  clientCount       = 0;
static bool     stateDirty        = false;
static uint32_t lastActivity      = 0;
static bool     failsafeTripped   = false;

// Chave seletora (valores já com debounce)
static bool     autoMode          = false;   // chave em LIGA
static bool     pulseSwitch       = false;   // chave em PULSA (ação ainda não definida)

static uint32_t restartAt         = 0;       // != 0: reinicia quando millis() passar disso
static volatile bool netDirty     = false;   // evento de rede a reportar na serial

// Destino das respostas: número do cliente WebSocket ou a serial (USB).
static constexpr uint8_t SERIAL_CLIENT = 0xFF;

// ----------------------------------------------------------------------------
//  Utilitários
// ----------------------------------------------------------------------------

// ETH.macAddress()/linkSpeed() com o driver parado geram "esp_eth_ioctl(356)".
static String ethMac()  { return ethStarted ? ETH.macAddress() : String(""); }
static int    ethMbps() { return ethStarted && ethLink ? ETH.linkSpeed() : 0; }
static String ipOrEmpty(IPAddress ip) { return ethHasIp ? ip.toString() : String(""); }

// Rede em uso (o que o DHCP entregou ou o IP fixo), para status e serial.
static void fillNet(JsonDocument& doc) {
    doc["eth_ok"]    = ethStarted;
    doc["phy_addr"]  = ethPhyAddr;
    doc["mac"]       = ethMac();
    doc["static_ip"] = net_config::get().staticIp;
    doc["link"]      = (bool)ethLink;
    doc["link_mbps"] = ethMbps();
    const bool ok = ethStarted && ethHasIp;
    doc["ip"]        = ok ? ETH.localIP().toString() : String("");
    doc["subnet"]    = ok ? ETH.subnetMask().toString() : String("");
    doc["gateway"]   = ok ? ETH.gatewayIP().toString() : String("");
    doc["dns"]       = ok ? ETH.dnsIP().toString() : String("");
}

static void fillRelays(JsonDocument& doc) {
    JsonArray arr = doc["relays"].to<JsonArray>();
    for (uint8_t i = 0; i < relays::count(); i++) arr.add(relays::get(i));
}

static String stateJson(const char* type) {
    JsonDocument doc;
    doc["type"] = type;
    if (strcmp(type, "hello") == 0) {
        doc["device"]  = net_config::get().hostname;
        doc["version"] = FIRMWARE_VERSION;
        doc["mac"]     = ethMac();
    }
    doc["mode"]         = autoMode ? "auto" : "manual";
    doc["switch_pulse"] = pulseSwitch;
    fillRelays(doc);
    String out;
    serializeJson(doc, out);
    return out;
}

// Status completo do firmware (HTTP /status e comando WebSocket "status").
static void fillStatus(JsonDocument& doc) {
    doc["device"]       = net_config::get().hostname;
    doc["version"]      = FIRMWARE_VERSION;
    doc["mode"]         = autoMode ? "auto" : "manual";
    doc["switch_pulse"] = pulseSwitch;
    fillNet(doc);
    doc["uptime_s"]     = millis() / 1000;
    doc["clients"]      = clientCount;
    doc["heap"]         = ESP.getFreeHeap();
    fillRelays(doc);
}

static void scheduleRestart(uint32_t delayMs) {
    restartAt = millis() + delayMs;
    if (restartAt == 0) restartAt = 1;
}

static void sendToAuthorized(const String& msg) {
    for (uint8_t i = 0; i < WEBSOCKETS_SERVER_CLIENT_MAX; i++) {
        if (authorized[i]) ws.sendTXT(i, msg.c_str(), msg.length());
    }
}

// Extrai o valor de "token=" da URL de conexão (ex.: "/?token=abc").
static bool tokenFromUrlOk(const char* url) {
    const char* p = strstr(url, "token=");
    if (!p) return false;
    p += 6;
    const char* end = strchr(p, '&');
    const size_t len = end ? (size_t)(end - p) : strlen(p);
    const String& token = net_config::get().token;
    return len == token.length() && strncmp(p, token.c_str(), len) == 0;
}

static void updateLedState() {
    using status_led::State;
    if (!ethLink)            status_led::setState(State::NO_LINK);
    else if (!ethHasIp)      status_led::setState(State::WAITING_IP);
    else                     status_led::setState(State::CONNECTED);
    status_led::setAuto(autoMode);
}

// ----------------------------------------------------------------------------
//  Chave seletora
// ----------------------------------------------------------------------------
//  LIGA    (GPIO13 em LOW): modo automático - relés comandados pela rede.
//  DESLIGA (ambos em HIGH): modo manual - comandos da rede bloqueados e
//                           todos os relés mantidos desligados.
//  PULSA   (GPIO17 em LOW): lido e reportado; ação ainda não definida.

struct DebouncedInput {
    uint8_t  pin;
    bool     stable;
    bool     raw;
    uint32_t since;
};

static DebouncedInput swAuto  = {SWITCH_AUTO_PIN, false, false, 0};
static DebouncedInput swPulse = {SWITCH_PULSE_PIN, false, false, 0};

static bool contactClosed(uint8_t pin) { return digitalRead(pin) == LOW; }

// Retorna true quando o estado estável muda.
static bool debounce(DebouncedInput& in) {
    const bool     active = contactClosed(in.pin);
    const uint32_t now    = millis();
    if (active != in.raw) {
        in.raw   = active;
        in.since = now;
    } else if (active != in.stable && now - in.since >= SWITCH_DEBOUNCE_MS) {
        in.stable = active;
        return true;
    }
    return false;
}

static void switchBegin() {
    pinMode(SWITCH_AUTO_PIN, INPUT_PULLUP);
    pinMode(SWITCH_PULSE_PIN, INPUT_PULLUP);
    delay(5);
    for (DebouncedInput* in : {&swAuto, &swPulse}) {
        in->raw = in->stable = contactClosed(in->pin);
        in->since = millis();
    }
    autoMode    = swAuto.stable;
    pulseSwitch = swPulse.stable;
    Serial.printf("[CHAVE] modo %s\n", autoMode ? "automatico" : "manual");
}

static void switchLoop() {
    if (debounce(swAuto)) {
        autoMode = swAuto.stable;
        Serial.printf("[CHAVE] modo %s\n", autoMode ? "automatico" : "manual");
        if (!autoMode) relays::setAll(false);
        stateDirty = true;   // avisa os clientes da troca de modo
    }
    if (debounce(swPulse)) {
        pulseSwitch = swPulse.stable;
        Serial.printf("[CHAVE] pulso %s\n", pulseSwitch ? "acionado" : "solto");
        stateDirty = true;
        // TODO: definir a ação da posição PULSA.
    }
}

// ----------------------------------------------------------------------------
//  Ethernet
// ----------------------------------------------------------------------------

static void onNetEvent(WiFiEvent_t event) {
    switch (event) {
        case ARDUINO_EVENT_ETH_START:
            ETH.setHostname(net_config::get().hostname.c_str());
            Serial.println("[ETH] iniciado");
            break;
        case ARDUINO_EVENT_ETH_CONNECTED:
            ethLink = true;
            netDirty = true;
            Serial.println("[ETH] link ok");
            break;
        case ARDUINO_EVENT_ETH_GOT_IP:
            ethHasIp = true;
            netDirty = true;
            Serial.printf("[ETH] %s: IP %s  mascara %s  gateway %s  DNS %s\n",
                          net_config::get().staticIp ? "IP fixo" : "DHCP",
                          ETH.localIP().toString().c_str(), ETH.subnetMask().toString().c_str(),
                          ETH.gatewayIP().toString().c_str(), ETH.dnsIP().toString().c_str());
            Serial.printf("[ETH] MAC %s  %d Mbps %s  PHY %d\n", ETH.macAddress().c_str(),
                          ETH.linkSpeed(), ETH.fullDuplex() ? "full" : "half", ethPhyAddr);
            break;
        case ARDUINO_EVENT_ETH_DISCONNECTED:
            ethLink = false;
            ethHasIp = false;
            netDirty = true;
            Serial.println("[ETH] link perdido");
            break;
        case ARDUINO_EVENT_ETH_STOP:
            ethLink = false;
            ethHasIp = false;
            netDirty = true;
            Serial.println("[ETH] parado");
            break;
        default:
            break;
    }
}

// Evento de rede na serial (para o programa do PC): {"type":"net",...}
static String netJson() {
    JsonDocument doc;
    doc["type"]      = "net";
    fillNet(doc);
    String out;
    serializeJson(doc, out);
    return out;
}

// ----------------------------------------------------------------------------
//  Configuração de rede (compartilhada por HTTP e serial)
// ----------------------------------------------------------------------------

static void fillConfig(JsonDocument& doc) {
    const net_config::Config& c = net_config::get();
    doc["static_ip"] = c.staticIp;
    doc["ip"]        = c.ip.toString();
    doc["gateway"]   = c.gateway.toString();
    doc["subnet"]    = c.subnet.toString();
    doc["dns"]       = c.dns.toString();
    doc["hostname"]  = c.hostname;   // o token nunca é devolvido
}

static bool parseIp(JsonVariantConst v, IPAddress& out) {
    return v.is<const char*>() && out.fromString(v.as<const char*>());
}

// Aplica os campos presentes em "body" sobre a configuração atual e grava.
static bool applyConfig(JsonVariantConst body, String& error) {
    net_config::Config c = net_config::get();
    if (body["static_ip"].is<bool>()) c.staticIp = body["static_ip"].as<bool>();
    if (c.staticIp) {
        if (!parseIp(body["ip"], c.ip))           { error = "ip invalido";      return false; }
        if (!parseIp(body["gateway"], c.gateway)) { error = "gateway invalido"; return false; }
        if (!parseIp(body["subnet"], c.subnet))   { error = "mascara invalida"; return false; }
        if (!parseIp(body["dns"], c.dns))         { error = "dns invalido";     return false; }
    }
    if (body["hostname"].is<const char*>()) c.hostname = body["hostname"].as<const char*>();
    if (body["token"].is<const char*>())    c.token    = body["token"].as<const char*>();
    if (!net_config::save(c, error)) return false;
    Serial.println("[CFG] configuracao de rede salva - reiniciando");
    return true;
}

// ----------------------------------------------------------------------------
//  Comandos (WebSocket e serial - mesmo formato JSON, uma mensagem por linha)
// ----------------------------------------------------------------------------
//  Entrada:
//    {"id":1,"cmd":"set","relay":1,"state":true}
//    {"id":2,"cmd":"toggle","relay":2}
//    {"id":3,"cmd":"pulse","relay":3,"ms":500}
//    {"id":4,"cmd":"all","state":false}
//    {"id":5,"cmd":"status"}
//    {"id":6,"cmd":"ping"}
//  Só pela serial (USB):
//    {"cmd":"config_get"}
//    {"cmd":"config_set","static_ip":true,"ip":"...","gateway":"...","subnet":"...",
//                        "dns":"...","hostname":"...","token":"..."}   (reinicia)
//    {"cmd":"config_reset"}                                            (reinicia)
//    {"cmd":"restart"}
//  Relés numerados de 1 a N. "id" é opcional e volta na resposta.
//
//  Saída:
//    {"type":"ack","id":1,"ok":true}
//    {"type":"error","id":1,"error":"..."}   ("modo manual" se a chave não está em LIGA)
//    {"type":"pong","id":6,"device":"...","version":"...","mode":"auto"}
//    {"type":"status","id":5,"mode":"auto","version":"...",...}   (resposta ao "status")
//    {"type":"config","static_ip":false,"ip":"...",...}           (resposta ao "config_get")
//    {"type":"state","mode":"auto","switch_pulse":false,"relays":[...]}   (a cada mudança)
//    {"type":"net","link":true,"ip":"...","link_mbps":100}        (só serial, a cada evento)
//    {"type":"hello",...,"relays":[...]}                          (WebSocket, ao conectar)

static void sendTo(uint8_t target, const String& msg) {
    if (target == SERIAL_CLIENT) Serial.println(msg);
    else ws.sendTXT(target, msg.c_str(), msg.length());
}

static void sendDoc(uint8_t target, JsonDocument& doc) {
    String out;
    serializeJson(doc, out);
    sendTo(target, out);
}

static void reply(uint8_t target, JsonVariantConst id, const char* type, const char* error = nullptr) {
    JsonDocument doc;
    doc["type"] = type;
    if (!id.isNull()) doc["id"] = id;
    if (strcmp(type, "ack") == 0) doc["ok"] = true;
    if (error) doc["error"] = error;
    sendDoc(target, doc);
}

// Comandos de manutenção aceitos só pela serial. Retorna true se tratou.
static bool handleSerialOnly(const char* cmd, JsonDocument& doc, JsonVariantConst id) {
    if (strcmp(cmd, "config_get") == 0) {
        JsonDocument out;
        out["type"] = "config";
        if (!id.isNull()) out["id"] = id;
        fillConfig(out);
        sendDoc(SERIAL_CLIENT, out);
        return true;
    }
    if (strcmp(cmd, "config_set") == 0) {
        String error;
        if (!applyConfig(doc.as<JsonVariantConst>(), error)) {
            reply(SERIAL_CLIENT, id, "error", error.c_str());
        } else {
            reply(SERIAL_CLIENT, id, "ack");
            scheduleRestart(500);
        }
        return true;
    }
    if (strcmp(cmd, "config_reset") == 0) {
        net_config::reset();
        Serial.println("[CFG] configuracao de rede apagada - reiniciando");
        reply(SERIAL_CLIENT, id, "ack");
        scheduleRestart(500);
        return true;
    }
    if (strcmp(cmd, "restart") == 0) {
        reply(SERIAL_CLIENT, id, "ack");
        scheduleRestart(300);
        return true;
    }
    return false;
}

static void handleCommand(uint8_t target, const uint8_t* payload, size_t length) {
    JsonDocument doc;
    if (deserializeJson(doc, payload, length)) {
        reply(target, JsonVariantConst(), "error", "json invalido");
        return;
    }

    JsonVariantConst id  = doc["id"];
    const char*      cmd = doc["cmd"] | "";

    lastActivity    = millis();
    failsafeTripped = false;
    status_led::activity();

    if (strcmp(cmd, "ping") == 0) {
        JsonDocument out;
        out["type"] = "pong";
        if (!id.isNull()) out["id"] = id;
        out["device"]  = net_config::get().hostname;
        out["version"] = FIRMWARE_VERSION;
        out["mode"]    = autoMode ? "auto" : "manual";
        sendDoc(target, out);
        return;
    }
    if (strcmp(cmd, "status") == 0) {
        JsonDocument st;
        st["type"] = "status";
        if (!id.isNull()) st["id"] = id;
        fillStatus(st);
        sendDoc(target, st);
        return;
    }
    if (target == SERIAL_CLIENT && handleSerialOnly(cmd, doc, id)) return;

    if (!autoMode) {
        return reply(target, id, "error", "modo manual");
    }
    if (strcmp(cmd, "all") == 0) {
        if (!doc["state"].is<bool>()) return reply(target, id, "error", "state ausente");
        relays::setAll(doc["state"].as<bool>());
        return reply(target, id, "ack");
    }

    const int relay = doc["relay"] | 0;
    if (relay < 1 || relay > relays::count()) {
        return reply(target, id, "error", "relay invalido");
    }
    const uint8_t idx = relay - 1;

    if (strcmp(cmd, "set") == 0) {
        if (!doc["state"].is<bool>()) return reply(target, id, "error", "state ausente");
        relays::set(idx, doc["state"].as<bool>());
    } else if (strcmp(cmd, "toggle") == 0) {
        relays::toggle(idx);
    } else if (strcmp(cmd, "pulse") == 0) {
        if (!relays::pulse(idx, doc["ms"] | 0)) return reply(target, id, "error", "ms invalido");
    } else {
        return reply(target, id, "error", "cmd desconhecido");
    }
    reply(target, id, "ack");
}

// ----------------------------------------------------------------------------
//  WebSocket
// ----------------------------------------------------------------------------

static void onWsEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
    switch (type) {
        case WStype_CONNECTED: {
            if (!tokenFromUrlOk((const char*)payload)) {
                Serial.printf("[WS] #%u token invalido (%s)\n", num, ws.remoteIP(num).toString().c_str());
                ws.disconnect(num);
                return;
            }
            authorized[num] = true;
            clientCount++;
            lastActivity    = millis();
            failsafeTripped = false;
            Serial.printf("[WS] #%u conectado de %s\n", num, ws.remoteIP(num).toString().c_str());
            String hello = stateJson("hello");
            ws.sendTXT(num, hello.c_str(), hello.length());
            break;
        }
        case WStype_DISCONNECTED:
            if (authorized[num]) {
                authorized[num] = false;
                if (clientCount) clientCount--;
                Serial.printf("[WS] #%u desconectado\n", num);
            }
            break;
        case WStype_TEXT:
            if (authorized[num]) handleCommand(num, payload, length);
            break;
        case WStype_PONG:
            if (authorized[num]) lastActivity = millis();
            break;
        default:
            break;
    }
}


// ----------------------------------------------------------------------------
//  HTTP: página de manutenção, status, configuração de rede e OTA
// ----------------------------------------------------------------------------
//  GET  /              página de manutenção (sem token; a página pede o token)
//  GET  /status        status do firmware                         [token]
//  GET  /api/config    configuração de rede salva                 [token]
//  POST /api/config    grava configuração de rede e reinicia      [token]
//  POST /api/update    grava firmware (.bin, multipart) e reinicia [token]
//  POST /api/restart   reinicia o módulo                          [token]
//  Token: header "Authorization: Bearer <token>" ou ?token=<token>.

static bool httpAuthorized() {
    const String& token = net_config::get().token;
    if (http.hasArg("token") && http.arg("token") == token) return true;
    return http.header("Authorization") == String("Bearer ") + token;
}

static void sendJson(int code, const JsonDocument& doc) {
    String out;
    serializeJson(doc, out);
    http.send(code, "application/json", out);
}

static void sendError(int code, const char* error) {
    JsonDocument doc;
    doc["error"] = error;
    sendJson(code, doc);
}

static bool requireAuth() {
    if (httpAuthorized()) return true;
    sendError(401, "unauthorized");
    return false;
}

static void handleRoot() {
    http.send_P(200, "text/html; charset=utf-8", WEB_UI_HTML);
}

static void handleStatus() {
    if (!requireAuth()) return;
    JsonDocument doc;
    fillStatus(doc);
    sendJson(200, doc);
}

static void handleGetConfig() {
    if (!requireAuth()) return;
    JsonDocument doc;
    fillConfig(doc);
    sendJson(200, doc);
}

static void handlePostConfig() {
    if (!requireAuth()) return;
    JsonDocument body;
    if (deserializeJson(body, http.arg("plain"))) return sendError(400, "json invalido");

    String error;
    if (!applyConfig(body.as<JsonVariantConst>(), error)) return sendError(400, error.c_str());

    JsonDocument doc;
    doc["ok"]      = true;
    doc["restart"] = true;
    sendJson(200, doc);
    scheduleRestart(1000);
}

static void handleRestart() {
    if (!requireAuth()) return;
    JsonDocument doc;
    doc["ok"] = true;
    sendJson(200, doc);
    scheduleRestart(500);
}

// OTA: o upload chega em partes por handleUpdateUpload(); ao final o
// WebServer chama handleUpdateDone() para responder.
static bool   otaAuthorized = false;
static String otaError;

static void handleUpdateUpload() {
    HTTPUpload& up = http.upload();
    switch (up.status) {
        case UPLOAD_FILE_START:
            otaError      = "";
            otaAuthorized = httpAuthorized();
            if (!otaAuthorized) return;
            Serial.printf("[OTA] recebendo %s\n", up.filename.c_str());
            relays::setAll(false);   // estado seguro durante a gravação
            if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) otaError = Update.errorString();
            break;
        case UPLOAD_FILE_WRITE:
            if (!otaAuthorized || otaError.length()) return;
            if (Update.write(up.buf, up.currentSize) != up.currentSize) {
                otaError = Update.errorString();
                Update.abort();
            }
            break;
        case UPLOAD_FILE_END:
            if (!otaAuthorized || otaError.length()) return;
            if (!Update.end(true)) otaError = Update.errorString();
            else Serial.printf("[OTA] %u bytes gravados\n", up.totalSize);
            break;
        case UPLOAD_FILE_ABORTED:
            if (otaAuthorized && Update.isRunning()) Update.abort();
            otaError = "upload abortado";
            break;
    }
}

static void handleUpdateDone() {
    if (!otaAuthorized) return sendError(401, "unauthorized");
    if (otaError.length()) {
        Serial.printf("[OTA] falha: %s\n", otaError.c_str());
        return sendError(500, otaError.c_str());
    }
    if (!Update.isFinished()) return sendError(400, "nenhum firmware recebido");

    JsonDocument doc;
    doc["ok"]      = true;
    doc["restart"] = true;
    sendJson(200, doc);
    scheduleRestart(1000);
}

// ----------------------------------------------------------------------------
//  Serial (USB, 115200 baud) - usada pelo programa do PC (interface/)
// ----------------------------------------------------------------------------
//  Linha começando com '{': comando JSON (mesmo formato do WebSocket, mais
//  os comandos de manutenção - ver "Comandos"). Resposta em uma linha JSON.
//  Texto simples (recuperação manual em um terminal):
//    "rede"        mostra a configuração atual
//    "reset-rede"  apaga a configuração salva (volta aos padrões do config.h)
//  Linhas de log começam com "[" e não são JSON.

static void serialLoop() {
    static String line;
    static bool   overflow = false;
    while (Serial.available()) {
        const char ch = Serial.read();
        if (ch != '\n' && ch != '\r') {
            if (line.length() < 512) line += ch;
            else overflow = true;
            continue;
        }
        line.trim();
        if (overflow) {
            reply(SERIAL_CLIENT, JsonVariantConst(), "error", "linha muito longa");
        } else if (line.startsWith("{")) {
            handleCommand(SERIAL_CLIENT, (const uint8_t*)line.c_str(), line.length());
        } else if (line == "reset-rede") {
            net_config::reset();
            Serial.println("[CFG] configuracao de rede apagada - reiniciando");
            scheduleRestart(200);
        } else if (line == "rede") {
            const net_config::Config& c = net_config::get();
            Serial.printf("[CFG] salvo: %s ip=%s gw=%s mask=%s dns=%s host=%s\n",
                          c.staticIp ? "fixo" : "dhcp", c.ip.toString().c_str(),
                          c.gateway.toString().c_str(), c.subnet.toString().c_str(),
                          c.dns.toString().c_str(), c.hostname.c_str());
            if (!ethStarted) {
                Serial.println("[CFG] em uso: Ethernet parada (LAN8720 nao iniciou)");
            } else {
                Serial.printf("[CFG] em uso: link %s  ip=%s gw=%s mask=%s dns=%s  mac=%s  phy=%d\n",
                              ethLink ? "ok" : "sem cabo",
                              ipOrEmpty(ETH.localIP()).c_str(), ipOrEmpty(ETH.gatewayIP()).c_str(),
                              ipOrEmpty(ETH.subnetMask()).c_str(), ipOrEmpty(ETH.dnsIP()).c_str(),
                              ethMac().c_str(), ethPhyAddr);
            }
        } else if (line.length()) {
            Serial.println("[?] comandos: JSON {\"cmd\":...} | rede | reset-rede");
        }
        line     = "";
        overflow = false;
    }
}

// ----------------------------------------------------------------------------
//  Início do LAN8720 com descoberta do endereço do PHY
// ----------------------------------------------------------------------------
//  O endereço do LAN8720 (0 ou 1, pelo pino PHYAD0) varia de placa para placa.
//  O ETH.begin() do core 2.0.x não aceita autodetecção e não pode ser chamado de
//  novo depois de falhar, então cada boot tenta um endereço: se falhar, grava o
//  próximo na NVS e reinicia. O que funcionar fica salvo. A memória RTC (mantida
//  no ESP.restart, perdida ao desenergizar) evita reiniciar para sempre: depois
//  de tentar 0 a 3 o módulo sobe sem rede e avisa na serial.

static constexpr uint32_t PHY_SCAN_MAGIC = 0x4C4F4B49;   // "LOKI"
RTC_NOINIT_ATTR static uint32_t phyScanMagic;
RTC_NOINIT_ATTR static uint8_t  phyScanTried;             // bit n = endereço n já tentado

static void startEthernet() {
    Preferences prefs;
    prefs.begin("eth", false);
    uint8_t addr = prefs.getUChar("phy", ETH_PHY_ADDR_CFG) & 0x03;

    if (phyScanMagic != PHY_SCAN_MAGIC) {   // energizou agora: começa do salvo
        phyScanMagic = PHY_SCAN_MAGIC;
        phyScanTried = 0;
    }
    phyScanTried |= 1 << addr;

    Serial.printf("[ETH] iniciando LAN8720 no endereco PHY %u\n", addr);
    if (ETH.begin(addr, ETH_PHY_POWER_PIN, ETH_MDC_PIN, ETH_MDIO_PIN,
                  ETH_PHY_LAN8720, ETH_CLK_MODE_CFG)) {
        ethStarted   = true;
        ethPhyAddr   = addr;
        phyScanTried = 0;
        if (prefs.getUChar("phy", 0xFF) != addr) prefs.putUChar("phy", addr);
        prefs.end();
        return;
    }

    for (uint8_t next = 0; next < 4; next++) {
        if (phyScanTried & (1 << next)) continue;
        Serial.printf("[ETH] LAN8720 nao respondeu no endereco %u - tentando %u (reiniciando)\n", addr, next);
        prefs.putUChar("phy", next);
        prefs.end();
        Serial.flush();
        delay(200);
        ESP.restart();
    }

    prefs.end();
    phyScanTried = 0;
    Serial.println("[ETH] LAN8720 nao respondeu em nenhum endereco (0-3). Verifique a alimentacao "
                   "do modulo e o clock de 50 MHz (GPIO0, enable no GPIO16). Rede desativada.");
}

// ----------------------------------------------------------------------------
//  Setup / loop
// ----------------------------------------------------------------------------

void setup() {
    relays::begin();          // primeiro: garante relés desligados no boot
    status_led::begin();

    Serial.begin(115200);
    Serial.printf("\n%s v%s\n", DEVICE_HOSTNAME, FIRMWARE_VERSION);

    net_config::begin();      // parâmetros de rede salvos na flash
    const net_config::Config& cfg = net_config::get();

    relays::onChange([] { stateDirty = true; });
    switchBegin();

    WiFi.onEvent(onNetEvent);
    startEthernet();
    if (!ethStarted) {
        // segue sem rede: relés desligados, serial (USB) continua respondendo
    } else if (cfg.staticIp) {
        ETH.config(cfg.ip, cfg.gateway, cfg.subnet, cfg.dns);
        Serial.printf("[ETH] IP fixo %s\n", cfg.ip.toString().c_str());
    } else {
        Serial.println("[ETH] DHCP");
    }

    ws.begin();
    ws.onEvent(onWsEvent);
    ws.enableHeartbeat(5000, 3000, 2);   // derruba clientes mortos em ~11 s

    const char* headers[] = {"Authorization"};
    http.collectHeaders(headers, 1);
    http.on("/", HTTP_GET, handleRoot);
    http.on("/status", HTTP_GET, handleStatus);
    http.on("/api/config", HTTP_GET, handleGetConfig);
    http.on("/api/config", HTTP_POST, handlePostConfig);
    http.on("/api/restart", HTTP_POST, handleRestart);
    http.on("/api/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
    http.onNotFound([] { sendError(404, "not found"); });
    http.begin();

    lastActivity = millis();
}

void loop() {
    ws.loop();
    http.handleClient();
    relays::loop();
    switchLoop();
    serialLoop();

    if (stateDirty) {
        stateDirty = false;
        const String st = stateJson("state");
        sendToAuthorized(st);
        Serial.println(st);
    }
    if (netDirty) {
        netDirty = false;
        Serial.println(netJson());
    }

#if FAILSAFE_TIMEOUT_MS > 0
    if (!failsafeTripped && millis() - lastActivity > FAILSAFE_TIMEOUT_MS) {
        failsafeTripped = true;
        relays::setAll(false);
        Serial.println("[FAILSAFE] sem atividade - relés desligados");
    }
#endif

    if (restartAt != 0 && (int32_t)(millis() - restartAt) >= 0) {
        relays::setAll(false);
        ws.disconnect();
        delay(100);
        ESP.restart();
    }

    updateLedState();
    status_led::loop();
}
