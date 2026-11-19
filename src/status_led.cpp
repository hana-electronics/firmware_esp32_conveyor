#include "status_led.h"

#include "config.h"

namespace status_led {

namespace {

State    current       = State::NO_LINK;
bool     autoMode      = false;
uint32_t activityUntil = 0;

bool blink(uint32_t periodMs) { return (millis() % periodMs) < (periodMs / 2); }

}  // namespace

void begin() {
    pinMode(LED_GREEN_PIN, OUTPUT);
    pinMode(LED_RED_PIN, OUTPUT);
    digitalWrite(LED_GREEN_PIN, LOW);
    digitalWrite(LED_RED_PIN, LOW);
}

void setState(State s) { current = s; }

void setAuto(bool on) { autoMode = on; }

void activity() { activityUntil = millis() + 60; }

void loop() {
    bool green = false;

    switch (current) {
        case State::NO_LINK:    green = false;         break;
        case State::WAITING_IP: green = blink(400);    break;
        case State::CONNECTED:  green = true;          break;
    }

    if ((int32_t)(activityUntil - millis()) > 0) green = !green;

    digitalWrite(LED_GREEN_PIN, green ? HIGH : LOW);
    digitalWrite(LED_RED_PIN, autoMode ? HIGH : LOW);
}

}  // namespace status_led
