#pragma once

#include <Arduino.h>

// LED verde (rede):
//   NO_LINK        apagado                        (sem cabo / PHY não iniciou)
//   WAITING_IP     piscando rápido (400 ms)       (link ok, aguardando IP)
//   CONNECTED      aceso fixo                     (Ethernet conectada, com IP)
//   CONNECTED_WIFI piscando lento (1 s / 1 s)     (Wi-Fi conectado, com IP)
//   + piscada rápida (inverte o verde) a cada comando recebido
// LED vermelho: aceso enquanto o modo automático estiver ativo (chave em LIGA).
namespace status_led {

enum class State { NO_LINK, WAITING_IP, CONNECTED, CONNECTED_WIFI };

void begin();
void loop();
void setState(State s);
void setAuto(bool on);
void activity();

}  // namespace status_led
