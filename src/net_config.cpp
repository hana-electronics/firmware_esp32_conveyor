#include "net_config.h"

#include <Preferences.h>

#include "config.h"

namespace net_config {

namespace {

constexpr const char* NVS_NAMESPACE = "netcfg";

Config current;

Config defaults() {
    Config c;
    c.staticIp = USE_STATIC_IP;
    c.ip       = STATIC_IP;
    c.gateway  = STATIC_GATEWAY;
    c.subnet   = STATIC_SUBNET;
    c.dns      = STATIC_DNS;
    c.hostname = DEVICE_HOSTNAME;
    c.token    = API_TOKEN;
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

}  // namespace

void begin() {
    current = defaults();

    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, true)) return;   // namespace ainda não existe
    if (prefs.isKey("static")) {
        current.staticIp = prefs.getBool("static", current.staticIp);
        current.ip       = IPAddress(prefs.getUInt("ip", current.ip));
        current.gateway  = IPAddress(prefs.getUInt("gw", current.gateway));
        current.subnet   = IPAddress(prefs.getUInt("mask", current.subnet));
        current.dns      = IPAddress(prefs.getUInt("dns", current.dns));
        current.hostname = prefs.getString("host", current.hostname);
        current.token    = prefs.getString("token", current.token);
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

    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) { error = "falha ao abrir NVS"; return false; }
    prefs.putUInt("ip", (uint32_t)cfg.ip);
    prefs.putUInt("gw", (uint32_t)cfg.gateway);
    prefs.putUInt("mask", (uint32_t)cfg.subnet);
    prefs.putUInt("dns", (uint32_t)cfg.dns);
    prefs.putString("host", cfg.hostname);
    prefs.putString("token", cfg.token);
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
