#include "board.h"

#include <driver/gpio.h>
#include <soc/gpio_reg.h>

#include "config.h"

namespace board {

namespace {

// Pinagem de cada placa (qtd. relés, R1..R4, LED verde, LED vermelho, chave AUTO, chave PULSO)
// DevKit: diagrama pág. 1/2 (U1 ESP32-DevKitC + U4 LAN8720)
constexpr Pins PINS_DEVKIT = {4, {15, 2, 4, 14}, 32, 33, 13, 17};
// WT32-ETH01: diagrama pág. 3 (U5 ESP32-ETH01 v1.4). Um relé só (R1), no GPIO4:
// GPIO35 só tem entrada, e GPIO2/GPIO12 são pinos de strapping.
// Chave PULSA ligada direto no EN (reset por hardware): sem leitura no firmware.
constexpr Pins PINS_WT32   = {1, {4, 0, 0, 0}, 14, 15, 17, NO_PIN};

constexpr uint8_t PROBE_CLK_PIN = 0;                   // clock de 50 MHz do PHY
constexpr uint8_t PROBE_EN_PIN  = ETH_PHY_POWER_PIN;   // enable do oscilador (16)

Type current      = Type::DEVKIT;
bool detectedAuto = false;
bool clkWithEnLow  = false;
bool clkWithEnHigh = false;

// true se o GPIO0 está oscilando (os dois níveis aparecem nas amostras).
// O intervalo entre leituras varia de propósito para não sincronizar com o
// clock de 50 MHz e ler sempre a mesma fase.
bool clockPresent() {
    constexpr uint32_t SAMPLES = 4096;
    uint32_t high = 0;
    for (uint32_t i = 0; i < SAMPLES; i++) {
        high += (REG_READ(GPIO_IN_REG) >> PROBE_CLK_PIN) & 1;
        for (volatile uint32_t j = 0; j < (i & 7); j++) {}
    }
    constexpr uint32_t MIN_LEVEL = SAMPLES / 32;
    return high > MIN_LEVEL && high < SAMPLES - MIN_LEVEL;
}

Type probe() {
    if (psramFound()) return Type::DEVKIT;   // WROVER: GPIO16 é da PSRAM, não mexer

    pinMode(PROBE_CLK_PIN, INPUT_PULLUP);
    pinMode(PROBE_EN_PIN, OUTPUT);

    digitalWrite(PROBE_EN_PIN, LOW);
    delay(10);
    clkWithEnLow = clockPresent();

    digitalWrite(PROBE_EN_PIN, HIGH);
    delay(20);                               // partida do oscilador
    clkWithEnHigh = clockPresent();

    digitalWrite(PROBE_EN_PIN, LOW);         // ETH.begin() religa se usar Ethernet

    // Assinatura do WT32-ETH01: clock só existe com o enable em HIGH.
    return (!clkWithEnLow && clkWithEnHigh) ? Type::WT32_ETH01 : Type::DEVKIT;
}

}  // namespace

void detect() {
#if defined(BOARD_FORCE) && BOARD_FORCE == 2
    current = Type::WT32_ETH01;
#elif defined(BOARD_FORCE) && BOARD_FORCE == 1
    current = Type::DEVKIT;
#else
    current      = probe();
    detectedAuto = true;
#endif
}

Type type() { return current; }

const char* name() { return current == Type::WT32_ETH01 ? "wt32-eth01" : "devkit"; }

const Pins& pins() { return current == Type::WT32_ETH01 ? PINS_WT32 : PINS_DEVKIT; }

bool autoDetected() { return detectedAuto; }

void printInfo() {
    if (detectedAuto) {
        Serial.printf("[PLACA] %s (detectada: clock GPIO0 com EN baixo=%s, alto=%s)\n", name(),
                      clkWithEnLow ? "sim" : "nao", clkWithEnHigh ? "sim" : "nao");
    } else {
        Serial.printf("[PLACA] %s (BOARD_FORCE)\n", name());
    }

    const Pins& p = pins();
    Serial.printf("[PLACA] %u rele(s) GPIO", p.relayCount);
    for (uint8_t i = 0; i < p.relayCount; i++) Serial.printf("%s%u", i ? "," : " ", p.relay[i]);
    Serial.printf(" | LED verde %u, vermelho %u | chave auto %u", p.ledGreen, p.ledRed,
                  p.switchAuto);
    if (p.switchPulse == NO_PIN) Serial.println(", pulso no EN (hardware)");
    else Serial.printf(", pulso %u\n", p.switchPulse);

    for (uint8_t i = 0; i < p.relayCount; i++) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(p.relay[i])) {
            Serial.printf("[PLACA] AVISO: R%u no GPIO%u, que so tem entrada - rele sem acionamento\n",
                          i + 1, p.relay[i]);
        }
        if (p.relay[i] == 12) {
            Serial.println("[PLACA] AVISO: rele no GPIO12 (strapping) - nivel alto no boot "
                           "seleciona flash 1,8 V e impede o boot");
        }
    }
    for (uint8_t pin : {p.switchAuto, p.switchPulse}) {
        if (pin != NO_PIN && !GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
            Serial.printf("[PLACA] GPIO%u sem pull-up interno - chave exige pull-up externo para 3V3\n",
                          pin);
        }
    }
}

}  // namespace board
