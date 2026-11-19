#pragma once

#include <Arduino.h>
#include <IPAddress.h>

// Parâmetros de rede salvos na flash (NVS). Carregados no boot, antes de
// iniciar o LAN8720, para o módulo subir com a rede já configurada.
// Na primeira inicialização (ou após reset) valem os padrões do config.h.
namespace net_config {

struct Config {
    bool      staticIp;
    IPAddress ip;
    IPAddress gateway;
    IPAddress subnet;
    IPAddress dns;
    String    hostname;
    String    token;
};

// Carrega da NVS (ou padrões). Chamar uma vez no setup().
void begin();

const Config& get();

// Valida e grava na NVS. Retorna false (com mensagem em "error") se inválido.
// A nova configuração só vale após reiniciar.
bool save(const Config& cfg, String& error);

// Apaga a configuração salva e volta aos padrões do config.h.
void reset();

}  // namespace net_config
