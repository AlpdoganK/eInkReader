// SSD1680 driver for the Waveshare 2.13" e-Paper HAT (V3/V4), from the earlier demo sketches.
// The panel is put into deep sleep after every refresh; each update wakes it with a reset.
#pragma once
#include <Arduino.h>
#include <SPI.h>
#include <driver/gpio.h>
#include "canvas.h"

constexpr uint8_t PIN_SCK  = 6;
constexpr uint8_t PIN_MOSI = 7;
constexpr uint8_t PIN_CS   = 18;
constexpr uint8_t PIN_DC   = 19;
constexpr uint8_t PIN_RST  = 20;
constexpr uint8_t PIN_BUSY = 3;

static SPISettings epdSpi(10000000, MSBFIRST, SPI_MODE0);
// What is on the glass now (base for partial refresh). In RTC memory, so the first page
// turn after deep sleep can still be a quick partial refresh.
RTC_DATA_ATTR static uint8_t epdShown[EPD_BUF_SIZE];
static void (*epdIdleHook)() = nullptr;  // called while waiting for the panel

static void epdWaitBusy(uint32_t timeoutMs = 10000) {
  uint32_t start = millis();
  delay(1);
  while (digitalRead(PIN_BUSY) == HIGH) {
    if (millis() - start > timeoutMs) { Serial.println("EPD: BUSY timeout - check wiring"); return; }
    if (epdIdleHook) epdIdleHook();
    delay(2);
  }
}

static void epdCommand(uint8_t cmd) {
  SPI.beginTransaction(epdSpi);
  digitalWrite(PIN_DC, LOW); digitalWrite(PIN_CS, LOW);
  SPI.transfer(cmd);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

static void epdData(uint8_t d) {
  SPI.beginTransaction(epdSpi);
  digitalWrite(PIN_DC, HIGH); digitalWrite(PIN_CS, LOW);
  SPI.transfer(d);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

static void epdDataBuf(const uint8_t *buf, size_t len) {
  SPI.beginTransaction(epdSpi);
  digitalWrite(PIN_DC, HIGH); digitalWrite(PIN_CS, LOW);
  SPI.writeBytes(buf, len);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

static void epdSetWindowAndCursor() {
  epdCommand(0x44); epdData(0x00); epdData(EPD_ROW_BYTES - 1);
  epdCommand(0x45); epdData(0x00); epdData(0x00);
  epdData((EPD_H - 1) & 0xFF); epdData((EPD_H - 1) >> 8);
  epdCommand(0x4E); epdData(0x00);
  epdCommand(0x4F); epdData(0x00); epdData(0x00);
}

static void epdWake() {
  digitalWrite(PIN_RST, HIGH); delay(10);
  digitalWrite(PIN_RST, LOW);  delay(2);
  digitalWrite(PIN_RST, HIGH); delay(10);
  epdWaitBusy();
  epdCommand(0x12);                                 // software reset
  epdWaitBusy();
  epdCommand(0x01);                                 // driver output control: 250 gates
  epdData((EPD_H - 1) & 0xFF); epdData((EPD_H - 1) >> 8); epdData(0x00);
  epdCommand(0x11); epdData(0x03);                  // data entry: X+, Y+
  epdSetWindowAndCursor();
  epdCommand(0x3C); epdData(0x05);                  // border waveform
  epdCommand(0x21); epdData(0x00); epdData(0x80);
  epdCommand(0x18); epdData(0x80);                  // internal temperature sensor
  epdWaitBusy();
}

static void epdSleep() {
  epdCommand(0x10); epdData(0x01);                  // deep sleep
  delay(5);
}

static const uint8_t EPD_OUT_PINS[] = {PIN_CS, PIN_RST, PIN_DC, PIN_SCK, PIN_MOSI};

static void epdBegin() {
  pinMode(PIN_CS, OUTPUT);  digitalWrite(PIN_CS, HIGH);
  pinMode(PIN_RST, OUTPUT); digitalWrite(PIN_RST, HIGH);
  pinMode(PIN_DC, OUTPUT);  digitalWrite(PIN_DC, LOW);
  pinMode(PIN_BUSY, INPUT);
  SPI.begin(PIN_SCK, -1, PIN_MOSI, -1);             // the panel is write-only
  for (uint8_t p : EPD_OUT_PINS) gpio_hold_dis((gpio_num_t)p);   // held since deep sleep
}

// Freeze the panel's inputs for deep sleep, so a floating RST or CS can't wake it.
static void epdHoldPins() {
  for (uint8_t p : EPD_OUT_PINS) gpio_hold_en((gpio_num_t)p);
}

// Full refresh: flashes, clears ghosting (~2 s).
static void epdShowFull(const uint8_t *buf) {
  epdWake();
  epdSetWindowAndCursor(); epdCommand(0x24); epdDataBuf(buf, EPD_BUF_SIZE);
  epdSetWindowAndCursor(); epdCommand(0x26); epdDataBuf(buf, EPD_BUF_SIZE);
  epdCommand(0x22); epdData(0xF7);
  epdCommand(0x20);
  epdWaitBusy();
  epdSleep();
  memcpy(epdShown, buf, EPD_BUF_SIZE);
}

// Partial refresh: no flashing (~0.4 s). The old image is re-sent as the base,
// so this works straight out of deep sleep.
static void epdShowPartial(const uint8_t *buf) {
  epdWake();
  epdCommand(0x3C); epdData(0x80);                  // border: hold
  epdSetWindowAndCursor(); epdCommand(0x26); epdDataBuf(epdShown, EPD_BUF_SIZE);
  epdSetWindowAndCursor(); epdCommand(0x24); epdDataBuf(buf, EPD_BUF_SIZE);
  epdCommand(0x22); epdData(0xFF);
  epdCommand(0x20);
  epdWaitBusy();
  epdSleep();
  memcpy(epdShown, buf, EPD_BUF_SIZE);
}
