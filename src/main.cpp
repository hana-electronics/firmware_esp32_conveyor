// Inter Loki - controlador de relés via Ethernet ou Wi-Fi
// ESP32 DevKit + LAN8720 externo ou WT32-ETH01 (LAN8720 integrado), detectado
// no boot (board.h), ou Wi-Fi interno. Comandos em tempo real via WebSocket (JSON).

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ETH.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <WiFi.h>
#include <Update.h>

#include <algorithm>
#include <vector>

#include "board.h"
#include "config.h"
#include "net_config.h"
#include "relays.h"
#include "status_led.h"
#include "web_ui.h"

static WebSocketsServer ws(WS_PORT);
static WebServer        http(HTTP_PORT);

static volatile bool netLink = false;
static volatile bool netHasIp = false;

static bool     authorized[WEBSOCKETS_SERVER_CLIENT_MAX] = {};
static uint8_t  clientCount       = 0;
static bool     stateDirty        = false;
static uint32_t lastActivity      = 0;
static bool     failsafeTripped   = false;

// Chave seletora (valores já com debounce)
static bool     autoMode          = false;   // chave em LIGA
static bool     pulseSwitch       = false;   // chave em PULSA (reinicia a ESP32)

static uint32_t restartAt         = 0;       // != 0: reinicia quando millis() passar disso
static volatile bool netDirty     = false;   // evento de rede a reportar na serial

// Destino das respostas: número do cliente WebSocket ou a serial (USB).
static constexpr uint8_t SERIAL_CLIENT = 0xFF;

// Interface de rede escolhida na configuração (fixa até reiniciar).
static bool wifiMode = false;

// Busca de redes Wi-Fi (assíncrona, tratada no loop)
static bool     scanActive        = false;
static bool     scanRadioTemp     = false;   // rádio ligado só para a busca (modo Ethernet)
static bool     scanReplySerial   = false;   // responder pela serial ao terminar
static String   scanReplyId;                  // "id" do comando serial (JSON), vazio = sem id
static String   scanResult        = "[]";    // última lista (JSON array)
static uint32_t wifiLastAttempt   = 0;

// ----------------------------------------------------------------------------
//  Interface de rede ativa
// ----------------------------------------------------------------------------

static IPAddress netIp()  { return wifiMode ? WiFi.localIP() : ETH.localIP(); }
static String    netMac() { return wifiMode ? WiFi.macAddress() : ETH.macAddress(); }
static int       netMbps() { return (!wifiMode && netLink) ? ETH.linkSpeed() : 0; }

static void fillNet(JsonDocument& doc) {
    doc["net_mode"]  = net_config::modeName(net_config::get().mode);
    doc["link"]      = (bool)netLink;
    doc["ip"]        = netHasIp ? netIp().toString() : String("");
    doc["link_mbps"] = netMbps();
    if (wifiMode) {
        doc["ssid"] = net_config::get().wifiSsid;
        doc["rssi"] = netLink ? WiFi.RSSI() : 0;
    }
}

// ----------------------------------------------------------------------------
//  Utilitários
// ----------------------------------------------------------------------------

static void fillRelays(JsonDocument& doc) {
    JsonArray arr = doc["relays"].to<JsonArray>();
    for (uint8_t i = 0; i < relays::count(); i++) arr.add(relays::get(i));
}

static String stateJson(const char* type) {
    JsonDocument doc;
    doc["type"] = type;
    if (strcmp(type, "hello") == 0) {
        doc["device"]    = net_config::get().hostname;
        doc["device_id"] = net_config::get().deviceId;
        doc["version"]   = FIRMWARE_VERSION;
        doc["board"]     = board::name();
        doc["mac"]       = netMac();
        doc["net_mode"]  = net_config::modeName(net_config::get().mode);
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
    doc["device_id"]    = net_config::get().deviceId;
    doc["version"]      = FIRMWARE_VERSION;
    doc["board"]        = board::name();
    doc["mode"]         = autoMode ? "auto" : "manual";
    doc["switch_pulse"] = pulseSwitch;
    doc["mac"]          = netMac();
    fillNet(doc);
    doc["ip"]           = netIp().toString();
    doc["static_ip"]    = net_config::get().staticIp;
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
    if (!netLink)            status_led::setState(State::NO_LINK);
    else if (!netHasIp)      status_led::setState(State::WAITING_IP);
    else if (wifiMode)       status_led::setState(State::CONNECTED_WIFI);
    else                     status_led::setState(State::CONNECTED);
    status_led::setAuto(autoMode);
}

// ----------------------------------------------------------------------------
//  Chave seletora
// ----------------------------------------------------------------------------
//  LIGA    (GPIO13 em LOW): modo automático - relés comandados pela rede.
//  DESLIGA (ambos em HIGH): modo manual - comandos da rede bloqueados e
//                           todos os relés mantidos desligados.
//  PULSA   (GPIO17 em LOW): reinicia a ESP32 (relés desligados antes).

struct DebouncedInput {
    uint8_t  pin;
    bool     stable;
    bool     raw;
    uint32_t since;
};

// Pinos preenchidos em switchBegin(), conforme a placa detectada.
static DebouncedInput swAuto  = {0, false, false, 0};
static DebouncedInput swPulse = {0, false, false, 0};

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
    swAuto.pin  = board::pins().switchAuto;
    swPulse.pin = board::pins().switchPulse;
    for (uint8_t pin : {swAuto.pin, swPulse.pin}) {
        if (pin == board::NO_PIN) continue;
        // GPIO34-39 não têm pull-up interno: depende do pull-up externo.
        pinMode(pin, GPIO_IS_VALID_OUTPUT_GPIO(pin) ? INPUT_PULLUP : INPUT);
    }
    delay(5);
    for (DebouncedInput* in : {&swAuto, &swPulse}) {
        if (in->pin == board::NO_PIN) continue;   // estável = solto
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
    // WT32-ETH01: chave PULSA no EN, reinicia por hardware (sem leitura aqui).
    if (swPulse.pin != board::NO_PIN && debounce(swPulse)) {
        pulseSwitch = swPulse.stable;
        Serial.printf("[CHAVE] pulso %s\n", pulseSwitch ? "acionado" : "solto");
        stateDirty = true;
        // Só na transição solto -> acionado: chave já em PULSA no boot não reinicia
        // (evita ciclo de resets se o contato travar).
        if (pulseSwitch && restartAt == 0) {
            Serial.println("[CHAVE] PULSA acionada - reiniciando a ESP32");
            scheduleRestart(300);   // relés desligados antes do reset (ver loop)
        }
    }
}

// ----------------------------------------------------------------------------
//  Rede: Ethernet ou Wi-Fi (só uma ativa, escolhida na configuração)
// ----------------------------------------------------------------------------

static void setLink(bool link, bool hasIp) {
    if (netLink == link && netHasIp == hasIp) return;
    netLink  = link;
    netHasIp = hasIp;
    netDirty = true;
}

static void onNetEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
    switch (event) {
        // ---- Ethernet
        case ARDUINO_EVENT_ETH_START:
            ETH.setHostname(net_config::get().hostname.c_str());
            Serial.println("[ETH] iniciado");
            break;
        case ARDUINO_EVENT_ETH_CONNECTED:
            setLink(true, false);
            Serial.println("[ETH] link ok");
            break;
        case ARDUINO_EVENT_ETH_GOT_IP:
            setLink(true, true);
            Serial.printf("[ETH] IP %s  MAC %s  %d Mbps %s\n",
                          ETH.localIP().toString().c_str(), ETH.macAddress().c_str(),
                          ETH.linkSpeed(), ETH.fullDuplex() ? "full" : "half");
            break;
        case ARDUINO_EVENT_ETH_DISCONNECTED:
            setLink(false, false);
            Serial.println("[ETH] link perdido");
            break;
        case ARDUINO_EVENT_ETH_STOP:
            setLink(false, false);
            Serial.println("[ETH] parado");
            break;

        // ---- Wi-Fi (ignorado no modo Ethernet: lá o rádio só liga para buscar redes)
        case ARDUINO_EVENT_WIFI_STA_CONNECTED:
            if (!wifiMode) break;
            setLink(true, false);
            Serial.printf("[WIFI] conectado a \"%s\"\n", net_config::get().wifiSsid.c_str());
            break;
        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            if (!wifiMode) break;
            setLink(true, true);
            Serial.printf("[WIFI] IP %s  MAC %s  %d dBm\n", WiFi.localIP().toString().c_str(),
                          WiFi.macAddress().c_str(), WiFi.RSSI());
            break;
        case ARDUINO_EVENT_WIFI_STA_LOST_IP:
            if (!wifiMode) break;
            setLink(netLink, false);
            Serial.println("[WIFI] IP perdido");
            break;
        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
            if (!wifiMode) break;
            if (netLink) {
                Serial.printf("[WIFI] desconectado (motivo %u)\n", info.wifi_sta_disconnected.reason);
            }
            setLink(false, false);
            break;
        default:
            break;
    }
}

// Evento de rede na serial (para o programa do PC): {"type":"net",...}
static String netJson() {
    JsonDocument doc;
    doc["type"] = "net";
    fillNet(doc);
    String out;
    serializeJson(doc, out);
    return out;
}

static void wifiConnect() {
    const net_config::Config& cfg = net_config::get();
    WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPassword.length() ? cfg.wifiPassword.c_str() : nullptr);
    wifiLastAttempt = millis();
}

static void startNetwork() {
    const net_config::Config& cfg = net_config::get();
    wifiMode = cfg.mode == net_config::Mode::WIFI;
    WiFi.onEvent(onNetEvent);

    if (wifiMode) {
        WiFi.persistent(false);                // SSID/senha ficam na NVS do próprio firmware
        WiFi.setHostname(cfg.hostname.c_str());
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        if (cfg.staticIp) {
            WiFi.config(cfg.ip, cfg.gateway, cfg.subnet, cfg.dns);
            Serial.printf("[WIFI] IP fixo %s\n", cfg.ip.toString().c_str());
        } else {
            Serial.println("[WIFI] DHCP");
        }
        if (cfg.wifiSsid.isEmpty()) {
            Serial.println("[WIFI] nenhuma rede configurada - use config_set ou reset-rede");
            return;
        }
        Serial.printf("[WIFI] conectando a \"%s\"...\n", cfg.wifiSsid.c_str());
        wifiConnect();
        return;
    }

    WiFi.mode(WIFI_OFF);
    if (!ETH.begin(ETH_PHY_ADDR_CFG, ETH_PHY_POWER_PIN, ETH_MDC_PIN, ETH_MDIO_PIN,
                   ETH_PHY_LAN8720, ETH_CLK_MODE_CFG)) {
        Serial.println("[ETH] falha ao iniciar o LAN8720 - verifique PHY addr/clock");
    }
    if (cfg.staticIp) {
        ETH.config(cfg.ip, cfg.gateway, cfg.subnet, cfg.dns);
        Serial.printf("[ETH] IP fixo %s\n", cfg.ip.toString().c_str());
    } else {
        Serial.println("[ETH] DHCP");
    }
}

// Nova tentativa periódica: o auto-reconnect do core não cobre todos os
// motivos (ex.: senha errada, roteador fora do ar por muito tempo).
static void wifiLoop() {
    if (!wifiMode || scanActive || net_config::get().wifiSsid.isEmpty()) return;
    if (WiFi.isConnected()) {
        wifiLastAttempt = millis();
        return;
    }
    if (millis() - wifiLastAttempt >= WIFI_RETRY_MS) {
        Serial.println("[WIFI] tentando reconectar...");
        WiFi.disconnect();
        wifiConnect();
    }
}

// ---- Busca de redes Wi-Fi ----------------------------------------------------
//  Assíncrona: começa em startWifiScan() e termina em scanLoop(). No modo
//  Ethernet o rádio liga só durante a busca.

static bool startWifiScan() {
    if (scanActive) return true;
    if (WiFi.getMode() == WIFI_OFF) {
        WiFi.mode(WIFI_STA);
        scanRadioTemp = true;
    }
    if (WiFi.scanNetworks(true) == WIFI_SCAN_FAILED) {
        if (scanRadioTemp) {
            WiFi.mode(WIFI_OFF);
            scanRadioTemp = false;
        }
        return false;
    }
    scanActive = true;
    Serial.println("[WIFI] procurando redes...");
    return true;
}

static void scanLoop() {
    if (!scanActive) return;
    const int16_t n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    scanActive = false;

    // Uma entrada por SSID (a de sinal mais forte), em ordem de sinal.
    struct Net { String ssid; int32_t rssi; bool secure; };
    std::vector<Net> nets;
    for (int16_t i = 0; i < n; i++) {
        const String ssid = WiFi.SSID(i);
        if (ssid.isEmpty()) continue;   // rede oculta
        const int32_t rssi = WiFi.RSSI(i);
        bool dup = false;
        for (Net& x : nets) {
            if (x.ssid == ssid) {
                if (rssi > x.rssi) x.rssi = rssi;
                dup = true;
                break;
            }
        }
        if (!dup) nets.push_back({ssid, rssi, WiFi.encryptionType(i) != WIFI_AUTH_OPEN});
    }
    WiFi.scanDelete();
    std::sort(nets.begin(), nets.end(), [](const Net& a, const Net& b) { return a.rssi > b.rssi; });

    JsonDocument list;
    JsonArray    arr = list.to<JsonArray>();
    for (const Net& x : nets) {
        if (arr.size() >= 20) break;
        JsonObject o = arr.add<JsonObject>();
        o["ssid"]   = x.ssid;
        o["rssi"]   = x.rssi;
        o["secure"] = x.secure;
    }
    if (scanRadioTemp) {
        WiFi.mode(WIFI_OFF);
        scanRadioTemp = false;
    }

    scanResult = "";
    serializeJson(list, scanResult);
    Serial.printf("[WIFI] %u rede(s) encontrada(s)\n", (unsigned)arr.size());

    if (scanReplySerial) {
        scanReplySerial = false;
        String out = "{\"type\":\"wifi_scan\",";
        if (scanReplyId.length()) out += "\"id\":" + scanReplyId + ",";
        out += "\"networks\":" + scanResult + "}";
        Serial.println(out);
    }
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
    doc["net_mode"]  = net_config::modeName(c.mode);
    doc["wifi_ssid"] = c.wifiSsid;   // a senha nunca é devolvida
    doc["wifi_has_password"] = c.wifiPassword.length() > 0;
    doc["device_id"] = c.deviceId;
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
    if (body["device_id"].is<const char*>()) c.deviceId = body["device_id"].as<const char*>();
    if (!body["net_mode"].isNull() && !net_config::parseMode(body["net_mode"] | "", c.mode)) {
        error = "net_mode invalido (eth ou wifi)";
        return false;
    }
    // Wi-Fi: sem "wifi_password" a senha salva é mantida, a não ser que a rede
    // mude (rede nova sem senha = rede aberta). "wifi_password":"" apaga a senha.
    if (body["wifi_ssid"].is<const char*>()) {
        const String ssid = body["wifi_ssid"].as<const char*>();
        if (ssid != c.wifiSsid && !body["wifi_password"].is<const char*>()) c.wifiPassword = "";
        c.wifiSsid = ssid;
    }
    if (body["wifi_password"].is<const char*>()) c.wifiPassword = body["wifi_password"].as<const char*>();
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
//    {"cmd":"config_set","net_mode":"wifi","wifi_ssid":"...","wifi_password":"...",
//                        "static_ip":true,"ip":"...","gateway":"...","subnet":"...",
//                        "dns":"...","hostname":"...","token":"...","device_id":"..."}  (reinicia)
//    {"cmd":"config_reset"}                                            (reinicia)
//    {"cmd":"wifi_scan"}                                               (procura redes)
//    {"cmd":"restart"}
//  Relés numerados de 1 a N. "id" é opcional e volta na resposta.
//
//  Saída:
//    {"type":"ack","id":1,"ok":true}
//    {"type":"error","id":1,"error":"..."}   ("modo manual" se a chave não está em LIGA)
//    {"type":"pong","id":6,"device":"...","device_id":"...","version":"...","mode":"auto"}
//    {"type":"status","id":5,"mode":"auto","version":"...",...}   (resposta ao "status")
//    {"type":"config","net_mode":"eth","static_ip":false,...}     (resposta ao "config_get")
//    {"type":"wifi_scan","networks":[{"ssid":"...","rssi":-60,"secure":true}]}
//    {"type":"state","mode":"auto","switch_pulse":false,"relays":[...]}   (a cada mudança)
//    {"type":"net","net_mode":"eth","link":true,"ip":"...","link_mbps":100}  (só serial)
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
    if (strcmp(cmd, "wifi_scan") == 0) {
        if (!startWifiScan()) {
            reply(SERIAL_CLIENT, id, "error", "falha ao procurar redes");
            return true;
        }
        scanReplySerial = true;
        scanReplyId     = "";
        if (!id.isNull()) serializeJson(id, scanReplyId);
        return true;   // resposta {"type":"wifi_scan",...} ao terminar (scanLoop)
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
        out["device"]    = net_config::get().hostname;
        out["device_id"] = net_config::get().deviceId;
        out["version"]   = FIRMWARE_VERSION;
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
//  POST /api/wifi/scan inicia busca de redes Wi-Fi                [token]
//  GET  /api/wifi/scan resultado da busca                         [token]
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

// POST inicia a busca de redes; GET devolve {"running":bool,"networks":[...]}
// (a última lista encontrada). A página repete o GET até running = false.
static void handleWifiScanStart() {
    if (!requireAuth()) return;
    if (!startWifiScan()) return sendError(500, "falha ao procurar redes");
    JsonDocument doc;
    doc["running"] = true;
    sendJson(200, doc);
}

static void handleWifiScanGet() {
    if (!requireAuth()) return;
    String out = String("{\"running\":") + (scanActive ? "true" : "false") +
                 ",\"networks\":" + scanResult + "}";
    http.send(200, "application/json", out);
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
            Serial.printf("[CFG] rede=%s ssid=\"%s\" %s ip=%s gw=%s mask=%s dns=%s host=%s id=%s | atual %s\n",
                          net_config::modeName(c.mode), c.wifiSsid.c_str(),
                          c.staticIp ? "fixo" : "dhcp", c.ip.toString().c_str(),
                          c.gateway.toString().c_str(), c.subnet.toString().c_str(),
                          c.dns.toString().c_str(), c.hostname.c_str(), c.deviceId.c_str(),
                          netIp().toString().c_str());
        } else if (line.length()) {
            Serial.println("[?] comandos: JSON {\"cmd\":...} | rede | reset-rede");
        }
        line     = "";
        overflow = false;
    }
}

// ----------------------------------------------------------------------------
//  Setup / loop
// ----------------------------------------------------------------------------

void setup() {
    board::detect();          // DevKit ou WT32-ETH01: define a pinagem (~30 ms)
    relays::begin();          // logo em seguida: garante relés desligados no boot
    status_led::begin();

    Serial.begin(115200);
    Serial.printf("\n%s v%s\n", DEVICE_HOSTNAME, FIRMWARE_VERSION);
    board::printInfo();

    net_config::begin();      // parâmetros de rede salvos na flash
    Serial.printf("ID %s | rede %s\n", net_config::get().deviceId.c_str(),
                  net_config::modeName(net_config::get().mode));

    relays::onChange([] { stateDirty = true; });
    switchBegin();

    startNetwork();           // Ethernet ou Wi-Fi, conforme a configuração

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
    http.on("/api/wifi/scan", HTTP_POST, handleWifiScanStart);
    http.on("/api/wifi/scan", HTTP_GET, handleWifiScanGet);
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
    scanLoop();
    wifiLoop();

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
