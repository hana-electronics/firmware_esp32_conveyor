#pragma once

#include <Arduino.h>
#include <ETH.h>

// ============================================================================
//  Identificação
// ============================================================================
#define DEVICE_HOSTNAME   "inter-loki"
#define FIRMWARE_VERSION  "1.3.0"

// Identificador do módulo (enviado em hello/status/pong). Vazio = "loki-" +
// final do MAC. Pode ser trocado pela página web, pela serial ou pelo
// programa do PC (fica salvo na NVS).
#define DEVICE_ID         ""

// ============================================================================
//  Rede
// ============================================================================
// Valores PADRÃO. Usados só até a primeira gravação pela página de
// manutenção (http://<ip>/), que salva IP, hostname e token na flash (NVS).
// Comando serial "reset-rede" volta a estes valores.
// Interface de rede: false = Ethernet (LAN8720); true = Wi-Fi. Só uma fica
// ativa. A rede Wi-Fi (SSID/senha) é salva na NVS ao configurar; os valores
// abaixo só valem até a primeira gravação.
#define USE_WIFI          false
#define WIFI_SSID         ""
#define WIFI_PASSWORD     ""
#define WIFI_RETRY_MS     30000   // nova tentativa se o Wi-Fi ficar sem conexão

// IP fixo ou DHCP: vale para a interface escolhida.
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
// Pinos de relés, LEDs e chave dependem da placa (DevKit ou WT32-ETH01) e
// ficam em src/board.cpp. A placa é detectada no boot (ver include/board.h).
static const uint8_t RELAY_MAX    = 4;   // máximo; a placa define quantos usa

// A maioria dos módulos de relé com optoacoplador é acionada em nível BAIXO.
#define RELAY_ACTIVE_LOW   true

#define PULSE_MAX_MS       60000   // duração máxima aceita no comando "pulse"

// ============================================================================
//  LEDs de status
// ============================================================================
// LED verde: rede conectada (Ethernet ou Wi-Fi, com IP).
// LED vermelho: modo automático ativo (chave em LIGA).
// Pinos: board::pins() (DevKit 32/33, WT32-ETH01 14/15).

// ============================================================================
//  Chave seletora (liga / desliga / pulsa) - blocos NA ligados ao GND
// ============================================================================
// Entrada em LOW = bloco fechado. Recomendado pull-up externo de 1k-2,2k
// para 3V3 (corrente de molhagem do contato); o pull-up interno fica ativo.
// No WT32-ETH01 a chave LIGA está no GPIO36, que NÃO tem pull-up interno:
// o pull-up externo é obrigatório.
// Pinos: board::pins() (DevKit 13/17, WT32-ETH01 36 / PULSA no EN).
#define SWITCH_DEBOUNCE_MS 50
