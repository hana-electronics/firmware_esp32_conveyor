#include "relays.h"

#include "config.h"

namespace relays {

namespace {

bool     state[RELAY_COUNT]    = {};
uint32_t pulseEnd[RELAY_COUNT] = {};   // 0 = sem pulso ativo
void (*changeCallback)()       = nullptr;

void write(uint8_t i, bool on) {
    digitalWrite(RELAY_PINS[i], (on ^ RELAY_ACTIVE_LOW) ? HIGH : LOW);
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
    for (uint8_t i = 0; i < RELAY_COUNT; i++) {
        state[i] = false;
        write(i, false);           // define o nível antes de virar saída
        pinMode(RELAY_PINS[i], OUTPUT);
        write(i, false);
    }
}

void loop() {
    const uint32_t now = millis();
    for (uint8_t i = 0; i < RELAY_COUNT; i++) {
        if (pulseEnd[i] != 0 && (int32_t)(now - pulseEnd[i]) >= 0) {
            apply(i, false);
        }
    }
}

bool set(uint8_t index, bool on) {
    if (index >= RELAY_COUNT) return false;
    apply(index, on);
    return true;
}

bool toggle(uint8_t index) {
    if (index >= RELAY_COUNT) return false;
    apply(index, !state[index]);
    return true;
}

bool pulse(uint8_t index, uint32_t ms) {
    if (index >= RELAY_COUNT || ms == 0 || ms > PULSE_MAX_MS) return false;
    apply(index, true);
    pulseEnd[index] = millis() + ms;
    if (pulseEnd[index] == 0) pulseEnd[index] = 1;
    return true;
}

void setAll(bool on) {
    for (uint8_t i = 0; i < RELAY_COUNT; i++) apply(i, on);
}

bool get(uint8_t index) { return index < RELAY_COUNT && state[index]; }

uint8_t count() { return RELAY_COUNT; }

void onChange(void (*callback)()) { changeCallback = callback; }

}  // namespace relays
