#include "relays.h"

#include "board.h"
#include "config.h"

namespace relays {

namespace {

bool     state[RELAY_MAX]    = {};
uint32_t pulseEnd[RELAY_MAX] = {};   // 0 = sem pulso ativo
void (*changeCallback)()       = nullptr;

uint8_t pin(uint8_t i) { return board::pins().relay[i]; }

// Pino só de entrada (GPIO34-39) não aciona nada: o estado é mantido só em memória.
bool drivable(uint8_t i) { return GPIO_IS_VALID_OUTPUT_GPIO(pin(i)); }

void write(uint8_t i, bool on) {
    if (!drivable(i)) return;
    digitalWrite(pin(i), (on ^ RELAY_ACTIVE_LOW) ? HIGH : LOW);
}

void apply(uint8_t i, bool on) {
    pulseEnd[i] = 0;
    if (state[i] == on) return;
    state[i] = on;
    write(i, on);
    if (changeCallback) changeCallback();
}

}  // namespace

void begin() {
    for (uint8_t i = 0; i < count(); i++) {
        state[i] = false;
        if (!drivable(i)) continue;
        write(i, false);           // define o nível antes de virar saída
        pinMode(pin(i), OUTPUT);
        write(i, false);
    }
}

void loop() {
    const uint32_t now = millis();
    for (uint8_t i = 0; i < count(); i++) {
        if (pulseEnd[i] != 0 && (int32_t)(now - pulseEnd[i]) >= 0) {
            apply(i, false);
        }
    }
}

bool set(uint8_t index, bool on) {
    if (index >= count()) return false;
    apply(index, on);
    return true;
}

bool toggle(uint8_t index) {
    if (index >= count()) return false;
    apply(index, !state[index]);
    return true;
}

bool pulse(uint8_t index, uint32_t ms) {
    if (index >= count() || ms == 0 || ms > PULSE_MAX_MS) return false;
    apply(index, true);
    pulseEnd[index] = millis() + ms;
    if (pulseEnd[index] == 0) pulseEnd[index] = 1;
    return true;
}

void setAll(bool on) {
    for (uint8_t i = 0; i < count(); i++) apply(i, on);
}

bool get(uint8_t index) { return index < count() && state[index]; }

uint8_t count() { return board::pins().relayCount; }

void onChange(void (*callback)()) { changeCallback = callback; }

}  // namespace relays
