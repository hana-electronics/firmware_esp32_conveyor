#include "status_led.h"

#include "board.h"
#include "config.h"

namespace status_led {

namespace {

State    current       = State::NO_LINK;
bool     autoMode      = false;
uint32_t activityUntil = 0;

bool blink(uint32_t periodMs) { return (millis() % periodMs) < (periodMs / 2); }

}  // namespace

void begin() {
    const board::Pins& p = board::pins();
    pinMode(p.ledGreen, OUTPUT);
    pinMode(p.ledRed, OUTPUT);
    digitalWrite(p.ledGreen, LOW);
    digitalWrite(p.ledRed, LOW);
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
        case State::CONNECTED_WIFI: green = blink(2000); break;
    }

    if ((int32_t)(activityUntil - millis()) > 0) green = !green;

    digitalWrite(board::pins().ledGreen, green ? HIGH : LOW);
    digitalWrite(board::pins().ledRed, autoMode ? HIGH : LOW);
}

}  // namespace status_led
