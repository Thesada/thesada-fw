// thesada-fw - LoRaRadio.cpp
// RadioLib SX1262 implementation. The only thesada-core header here is the
// pure lora_units_policy.h, so RadioLib's `class Module` is the only `Module`
// in scope (thesada-core defines its own). Sequence matches the validated bench
// probe: FSPI, DIO1 NC (poll getIrqFlags), MCU RF switch via setRfSwitchPins.
// SPDX-License-Identifier: GPL-3.0-only
#include "LoRaRadio.h"
#include <RadioLib.h>
#include <lora_units_policy.h>
#include <SPI.h>

// A missing SX1262 holds BUSY. RadioLib waits that out and the task watchdog fires.
static bool sx1262Answers(uint8_t nss, uint8_t sck, uint8_t miso, uint8_t mosi,
                          uint8_t nrst, uint8_t busy) {
  pinMode(nrst, OUTPUT);
  pinMode(nss, OUTPUT);
  pinMode(busy, INPUT);
  digitalWrite(nss, HIGH);
  digitalWrite(nrst, LOW);
  delay(2);
  digitalWrite(nrst, HIGH);

  uint32_t t0 = millis();
  while (digitalRead(busy) == HIGH && (uint32_t)(millis() - t0) < 20) delay(1);
  if (digitalRead(busy) == HIGH) return false;

  SPIClass spi(FSPI);
  spi.begin(sck, miso, mosi, nss);
  spi.beginTransaction(SPISettings(2000000, MSBFIRST, SPI_MODE0));
  digitalWrite(nss, LOW);
  spi.transfer(0xC0);
  uint8_t st = spi.transfer(0x00);
  digitalWrite(nss, HIGH);
  spi.endTransaction();
  spi.end();

  if (st == 0x00 || st == 0xFF) return false;
  uint8_t mode = (st >> 4) & 0x07;
  return mode >= 2 && mode <= 6;
}

// Bring up SPI + radio core, then the RF switch. Returns RadioLib status.
int LoRaRadio::begin(uint8_t nss, uint8_t sck, uint8_t miso, uint8_t mosi,
                     uint8_t nrst, uint8_t busy, uint8_t rxen, uint8_t txen,
                     float freq, float bw, uint8_t sf, uint8_t cr,
                     uint8_t syncWord, int8_t power, uint16_t preamble) {
  if (!sx1262Answers(nss, sck, miso, mosi, nrst, busy)) return ERR_NO_MODULE;
  _spi = new SPIClass(FSPI);
  _spi->begin(sck, miso, mosi, nss);
  _radio = new SX1262(new Module(nss, RADIOLIB_NC, nrst, busy, *_spi));

  ConfigLoRa_t cfg;
  cfg.frequency       = lora::mhzToHz(freq);
  cfg.bandwidth       = lora::khzToHz(bw);
  cfg.spreadingFactor = sf;
  cfg.codingRate      = cr;
  cfg.syncWord        = syncWord;
  cfg.power           = power;
  cfg.preambleLength  = preamble;
  _radio->tcxoVoltage = RadioLibTCXOVoltage_t::Voltage1V6;
  int st = _radio->begin(cfg);
  if (st == RADIOLIB_ERR_NONE) _radio->setRfSwitchPins(rxen, txen);
  return st;
}

// Poll TX_DONE up to timeoutMs, then finish. Leaves the radio in standby.
static bool waitTxDone(SX1262* radio, uint32_t timeoutMs) {
  uint32_t t0 = millis();
  bool done = false;
  while (millis() - t0 < timeoutMs) {
    if (radio->getIrqFlags() & RADIOLIB_SX126X_IRQ_TX_DONE) { done = true; break; }
    delay(2);
  }
  radio->finishTransmit();
  return done;
}

bool LoRaRadio::transmit(const char* msg, uint32_t timeoutMs) {
  _radio->standby();
  if (_radio->startTransmit(msg) != RADIOLIB_ERR_NONE) {
    _radio->finishTransmit();
    return false;
  }
  return waitTxDone(_radio, timeoutMs);
}

bool LoRaRadio::transmit(const uint8_t* data, size_t len, uint32_t timeoutMs) {
  _radio->standby();
  if (_radio->startTransmit(data, len) != RADIOLIB_ERR_NONE) {
    _radio->finishTransmit();
    return false;
  }
  return waitTxDone(_radio, timeoutMs);
}

void LoRaRadio::startReceive() { _radio->startReceive(); }
void LoRaRadio::standby()      { _radio->standby(); }

// DIO1 is NC on this board, so RX completion is detected by polling the IRQ
// flags rather than an interrupt. Re-arms continuous RX before returning.
bool LoRaRadio::poll(LoRaRx& out) {
  uint32_t f = _radio->getIrqFlags();
  if (!(f & RADIOLIB_SX126X_IRQ_RX_DONE)) return false;

  out.crcErr   = (f & RADIOLIB_SX126X_IRQ_CRC_ERR) != 0;
  out.len      = _radio->getPacketLength();
  if (out.len > sizeof(out.data)) out.len = sizeof(out.data);
  out.received = (_radio->readData(out.data, out.len) == RADIOLIB_ERR_NONE);
  out.rssi     = _radio->getRSSI();
  out.snr      = _radio->getSNR();
  _radio->startReceive();
  return true;
}

float LoRaRadio::instantRssi() { return _radio->getRSSI(false); }
