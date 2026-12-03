#pragma once

#include <Arduino.h>
#include <IPAddress.h>

// Parâmetros de rede salvos na flash (NVS). Carregados no boot, antes de
// iniciar a rede, para o módulo subir já configurado.
// Na primeira inicialização (ou após reset) valem os padrões do config.h.
namespace net_config {

// Interface de rede ativa. Só uma funciona por vez.
enum class Mode : uint8_t { ETH = 0, WIFI = 1 };

struct Config {
    Mode      mode;
    bool      staticIp;      // vale para a interface escolhida
    IPAddress ip;
    IPAddress gateway;
    IPAddress subnet;
    IPAddress dns;
    String    hostname;
    String    token;
    String    wifiSsid;      // última rede Wi-Fi configurada
    String    wifiPassword;  // nunca é devolvida pela API
    String    deviceId;      // identificador do módulo (hello/status/pong)
};

const char* modeName(Mode m);              // "eth" / "wifi"
bool        parseMode(const char* s, Mode& out);

// Carrega da NVS (ou padrões). Chamar uma vez no setup().
void begin();

const Config& get();

// Valida e grava na NVS. Retorna false (com mensagem em "error") se inválido.
// A nova configuração só vale após reiniciar.
bool save(const Config& cfg, String& error);

// Apaga a configuração salva e volta aos padrões do config.h.
void reset();

}  // namespace net_config
