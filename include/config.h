#pragma once

#include <Arduino.h>
#include <ETH.h>

// ============================================================================
//  Identificação
// ============================================================================
#define DEVICE_HOSTNAME   "inter-loki"
#define FIRMWARE_VERSION  "1.2.1"

// ============================================================================
//  Rede
// ============================================================================
// Valores PADRÃO. Usados só até a primeira gravação pela página de
// manutenção (http://<ip>/), que salva IP, hostname e token na flash (NVS).
// Comando serial "reset-rede" volta a estes valores.
// true = IP fixo (recomendado em infraestrutura); false = DHCP
#define USE_STATIC_IP     false
#define STATIC_IP         IPAddress(192, 168, 1, 50)
#define STATIC_GATEWAY    IPAddress(192, 168, 1, 1)
#define STATIC_SUBNET     IPAddress(255, 255, 255, 0)
#define STATIC_DNS        IPAddress(192, 168, 1, 1)

#define WS_PORT           81      // WebSocket de comandos (ws://<ip>:81/?token=...)
#define HTTP_PORT         80      // HTTP: página de manutenção, /status, config e OTA

// Token exigido na conexão WebSocket (query string) e no HTTP (header
// "Authorization: Bearer <token>" ou ?token=). Troque antes de instalar!
#define API_TOKEN         "troque-este-token"


// ============================================================================
//  Fail-safe
// ============================================================================
// Se > 0: desliga todos os relés quando nenhum cliente enviar mensagem
// (comando ou ping) dentro desse intervalo. 0 = desativado (relés mantêm estado).
#define FAILSAFE_TIMEOUT_MS   0

// ============================================================================
//  LAN8720 (RMII) - pinos de dados são fixos no ESP32:
//  TX0=19 TX1=22 TX_EN=21 RX0=25 RX1=26 CRS_DV=27 MDC=23 MDIO=18
// ============================================================================
#define ETH_PHY_ADDR_CFG   1                    // 1º endereço tentado; se o PHY não responder o
                                                // firmware tenta 0-3 sozinho e salva o que funcionar
#define ETH_PHY_POWER_PIN  16                   // enable do oscilador de 50 MHz
#define ETH_MDC_PIN        23
#define ETH_MDIO_PIN       18
#define ETH_CLK_MODE_CFG   ETH_CLOCK_GPIO0_IN   // clock do oscilador entra no GPIO0

// ============================================================================
//  Relés
// ============================================================================
static const uint8_t RELAY_PINS[] = {15, 2, 4, 14};
static const uint8_t RELAY_COUNT  = sizeof(RELAY_PINS) / sizeof(RELAY_PINS[0]);

// A maioria dos módulos de relé com optoacoplador é acionada em nível BAIXO.
#define RELAY_ACTIVE_LOW   true

#define PULSE_MAX_MS       60000   // duração máxima aceita no comando "pulse"

// ============================================================================
//  LEDs de status
// ============================================================================
#define LED_GREEN_PIN      32   // rede: conectado via Ethernet (com IP)
#define LED_RED_PIN        33   // modo automático ativo (chave em LIGA)

// ============================================================================
//  Chave seletora (liga / desliga / pulsa) - blocos NA ligados ao GND
// ============================================================================
// Entrada em LOW = bloco fechado. Recomendado pull-up externo de 1k-2,2k
// para 3V3 (corrente de molhagem do contato); o pull-up interno fica ativo.
#define SWITCH_AUTO_PIN    13   // CHAVE_LIGA: posição LIGA = modo automático
#define SWITCH_PULSE_PIN   17   // CHAVE_PULSO: posição PULSA (retorno por mola)
#define SWITCH_DEBOUNCE_MS 50
