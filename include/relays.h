#pragma once

#include <Arduino.h>

namespace relays {

// Configura os pinos e garante todos desligados. Chamar o mais cedo possível.
void begin();

// Deve ser chamado no loop (encerra pulsos).
void loop();

// index: 0..RELAY_COUNT-1. Retorna false se índice inválido.
bool set(uint8_t index, bool on);
bool toggle(uint8_t index);
bool pulse(uint8_t index, uint32_t ms);
void setAll(bool on);

bool get(uint8_t index);
uint8_t count();

// Chamado sempre que algum relé muda de estado.
void onChange(void (*callback)());

}  // namespace relays
