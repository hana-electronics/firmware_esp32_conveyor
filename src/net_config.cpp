#include "net_config.h"

#include <Preferences.h>

#include "config.h"

namespace net_config {

namespace {

constexpr const char* NVS_NAMESPACE = "netcfg";

Config current;

// ID padrão: DEVICE_ID do config.h ou, se vazio, "loki-" + final do MAC.
String defaultDeviceId() {
    if (strlen(DEVICE_ID) > 0) return DEVICE_ID;
    const uint64_t mac = ESP.getEfuseMac();   // bytes do MAC em ordem little-endian
    char buf[16];
    snprintf(buf, sizeof(buf), "loki-%02x%02x%02x",
             (uint8_t)(mac >> 24), (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
    return buf;
}

Config defaults() {
    Config c;
    c.mode         = USE_WIFI ? Mode::WIFI : Mode::ETH;
    c.staticIp     = USE_STATIC_IP;
    c.ip           = STATIC_IP;
    c.gateway      = STATIC_GATEWAY;
    c.subnet       = STATIC_SUBNET;
    c.dns          = STATIC_DNS;
    c.hostname     = DEVICE_HOSTNAME;
    c.token        = API_TOKEN;
    c.wifiSsid     = WIFI_SSID;
    c.wifiPassword = WIFI_PASSWORD;
    c.deviceId     = defaultDeviceId();
    return c;
}

bool validHostname(const String& h) {
    if (h.isEmpty() || h.length() > 32) return false;
    for (size_t i = 0; i < h.length(); i++) {
        const char ch = h[i];
        if (!isalnum((unsigned char)ch) && ch != '-') return false;
    }
    return h[0] != '-' && h[h.length() - 1] != '-';
}

bool validDeviceId(const String& id) {
    if (id.isEmpty() || id.length() > 32) return false;
    for (size_t i = 0; i < id.length(); i++) {
        const char ch = id[i];
        if (!isalnum((unsigned char)ch) && ch != '-' && ch != '_' && ch != '.') return false;
    }
    return true;
}

}  // namespace

const char* modeName(Mode m) { return m == Mode::WIFI ? "wifi" : "eth"; }

bool parseMode(const char* s, Mode& out) {
    if (!s) return false;
    if (strcmp(s, "eth") == 0)  { out = Mode::ETH;  return true; }
    if (strcmp(s, "wifi") == 0) { out = Mode::WIFI; return true; }
    return false;
}

void begin() {
    current = defaults();

    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, true)) return;   // namespace ainda não existe
    if (prefs.isKey("static")) {
        current.mode         = prefs.getUChar("mode", (uint8_t)current.mode) == (uint8_t)Mode::WIFI
                                   ? Mode::WIFI : Mode::ETH;
        current.staticIp     = prefs.getBool("static", current.staticIp);
        current.ip           = IPAddress(prefs.getUInt("ip", current.ip));
        current.gateway      = IPAddress(prefs.getUInt("gw", current.gateway));
        current.subnet       = IPAddress(prefs.getUInt("mask", current.subnet));
        current.dns          = IPAddress(prefs.getUInt("dns", current.dns));
        current.hostname     = prefs.getString("host", current.hostname);
        current.token        = prefs.getString("token", current.token);
        current.wifiSsid     = prefs.getString("ssid", current.wifiSsid);
        current.wifiPassword = prefs.getString("wpass", current.wifiPassword);
        current.deviceId     = prefs.getString("devid", current.deviceId);
    }
    prefs.end();
}

const Config& get() { return current; }

bool save(const Config& cfg, String& error) {
    if (cfg.staticIp) {
        if (cfg.ip == IPAddress(0, 0, 0, 0))     { error = "ip invalido";      return false; }
        if (cfg.subnet == IPAddress(0, 0, 0, 0)) { error = "mascara invalida"; return false; }
    }
    if (!validHostname(cfg.hostname)) {
        error = "hostname invalido (letras, numeros e '-', ate 32)";
        return false;
    }
    if (cfg.token.length() < 8 || cfg.token.length() > 64) {
        error = "token deve ter de 8 a 64 caracteres";
        return false;
    }
    if (!validDeviceId(cfg.deviceId)) {
        error = "device_id invalido (letras, numeros, '-', '_' e '.', ate 32)";
        return false;
    }
    if (cfg.wifiSsid.length() > 32) { error = "wifi_ssid ate 32 caracteres"; return false; }
    if (cfg.mode == Mode::WIFI && cfg.wifiSsid.isEmpty()) {
        error = "wifi_ssid obrigatorio no modo wifi";
        return false;
    }
    const size_t pl = cfg.wifiPassword.length();
    if (pl != 0 && (pl < 8 || pl > 64)) {
        error = "wifi_password deve ter de 8 a 64 caracteres (vazio = rede aberta)";
        return false;
    }

    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) { error = "falha ao abrir NVS"; return false; }
    prefs.putUChar("mode", (uint8_t)cfg.mode);
    prefs.putUInt("ip", (uint32_t)cfg.ip);
    prefs.putUInt("gw", (uint32_t)cfg.gateway);
    prefs.putUInt("mask", (uint32_t)cfg.subnet);
    prefs.putUInt("dns", (uint32_t)cfg.dns);
    prefs.putString("host", cfg.hostname);
    prefs.putString("token", cfg.token);
    prefs.putString("ssid", cfg.wifiSsid);
    prefs.putString("wpass", cfg.wifiPassword);
    prefs.putString("devid", cfg.deviceId);
    prefs.putBool("static", cfg.staticIp);   // por último: marca config completa
    prefs.end();

    current = cfg;
    return true;
}

void reset() {
    Preferences prefs;
    if (prefs.begin(NVS_NAMESPACE, false)) {
        prefs.clear();
        prefs.end();
    }
    current = defaults();
}

}  // namespace net_config
