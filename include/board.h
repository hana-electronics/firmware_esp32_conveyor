#pragma once

#include <Arduino.h>

// Placa em que o firmware está rodando. Detectada no boot (board::detect),
// antes de qualquer pino de relé/LED/chave ser configurado.
//
//   DEVKIT      ESP32 DevKitC + módulo LAN8720 externo  (diagrama, pág. 1/2)
//   WT32_ETH01  ESP32-ETH01 v1.4 com LAN8720 integrado  (diagrama, pág. 3)
//
// Detecção: no WT32-ETH01 o oscilador de 50 MHz do PHY só liga com GPIO16 em
// HIGH e o clock entra no GPIO0. Com GPIO16 em LOW o GPIO0 fica parado; com
// GPIO16 em HIGH ele oscila. No DevKit o GPIO16 não está ligado, então o
// clock no GPIO0 (se houver) não depende dele. Qualquer resultado diferente
// da assinatura do WT32-ETH01 cai em DEVKIT.
//
// Para pular a detecção, defina no platformio.ini:
//   -DBOARD_FORCE=1   (DevKit)    ou    -DBOARD_FORCE=2   (WT32-ETH01)
namespace board {

enum class Type : uint8_t { DEVKIT = 1, WT32_ETH01 = 2 };

struct Pins {
    uint8_t relayCount;   // relés usados nesta placa (1..RELAY_MAX)
    uint8_t relay[4];     // R1..R4 (só os primeiros relayCount valem)
    uint8_t ledGreen;     // rede
    uint8_t ledRed;       // modo automático
    uint8_t switchAuto;   // CHAVE_AUTO  (contato NA ao GND)
    uint8_t switchPulse;  // CHAVE_PULSO (contato NA ao GND); NO_PIN = sem leitura
};

// Função sem pino nesta placa.
constexpr uint8_t NO_PIN = 0xFF;

// Detecta a placa. Chamar primeiro no setup(), antes de relays::begin().
void detect();

Type        type();
const char* name();          // "devkit" / "wt32-eth01"
const Pins& pins();
bool        autoDetected();  // false se veio de BOARD_FORCE

// Escreve na serial a placa e avisos de pinos problemáticos.
// Chamar depois de Serial.begin().
void printInfo();

}  // namespace board
