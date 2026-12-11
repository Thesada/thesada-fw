// thesada-fw - Cellular.h
// SIM7080G modem: PMU, registration, bearer and plain TCP sockets. TLS and MQTT run on the ESP32.
// CellularModule picks the network, this class owns bring-up, recovery and sockets.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <Arduino.h>
#include <Client.h>
#include <functional>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

class Cellular {
public:
  // Makes both modem sockets. Loop task, before any other task can touch them.
  static void makeSockets();
  // RAII recursive-mutex guard for the AT bus. Every Serial1 / TinyGSM call site takes one.
  // Waits 30 s in 1 s slices (watchdog-safe), 0 = try-acquire. A nested console line is refused.
  class ATGuard {
  public:
    explicit ATGuard(uint32_t timeoutMs = 30000);
    ~ATGuard();
    bool ok() const { return _held; }
    // Release the bus for ~pauseMs while pumping console and watchdog, then re-acquire (60 s budget).
    // No AT or Serial1 while paused. If re-acquire fails, ok() turns false.
    void pause(uint32_t pauseMs);
    ATGuard(const ATGuard&) = delete;
    ATGuard& operator=(const ATGuard&) = delete;
  private:
    bool _held;
  };

  // Power and AT-verify the modem without registering, for GNSS (shares the modem core).
  // Idempotent, any task, takes the AT bus. out: true if AT-OK after the call.
  static bool powerOn();

  // Result of one Cellular::tickActivation() call.
  enum class ActStatus {
    PENDING,  // bring-up still walking its phases - poll again next tick
    DONE,     // modem registered + bearer up; sockets usable
    FAILED,   // hard failure (modem dead / SIM absent / activation timeout)
  };

  // Advance bring-up by one phase (power, SIM, radio, registration, bearer) and return fast.
  // DONE if already up. cellular.activation_timeout_ms (30 min) expiry hard-resets and returns FAILED.
  static ActStatus tickActivation();

  // Cellular-only recovery: re-register and re-open the bearer on a drop. CellularModule owns WiFi.
  static void loop();

  // True when activation finished and the last health probe saw
  // registration and an active bearer.
  static bool connected();

  // True once activation reached DONE and until a hard reset or
  // dataLinkDown() clears it.
  static bool activated() { return _started; }

  // Plain TCP sockets on the modem. Each is an Arduino Client that takes
  // the AT bus per exchange. They live for the whole program.
  static constexpr uint8_t TCP_SLOTS      = 2;
  static constexpr uint8_t TCP_SLOT_MQTT  = 0;
  static constexpr uint8_t TCP_SLOT_HTTPS = 1;
  // in: slot index. out: socket client, nullptr for an unknown slot.
  static Client* tcpClient(uint8_t slot);

  // Last cached signal quality from AT+CSQ. 0..31 valid, 99 = unknown.
  // Updated by Cellular::loop() when started; returns 99 before first sample.
  static int  getSignalQuality();

  // Raw AT passthrough, bypasses TinyGSM so it works in any state. cmd without "AT" (e.g. "+CSQ").
  // Give slow commands like an operator scan >= 120 s.
  static void atPassthrough(const char* cmd, uint32_t timeoutMs,
                            std::function<void(const char*)> emit);

  // True once the modem answers AT. GNSS needs this (shared modem core), not registration.
  static bool isModemAlive();

  // Last-resort reset: PowerManager::resetModem(), PWRKEY pulse, AT wait. Clears state and closes every
  // socket so CellularModule re-walks activation. out: true if AT answers within budget.
  static bool hardReset();

  // HTTPS GET on TCP_SLOT_HTTPS, busy slot gives false. caPem nullptr = insecure, rangeEnd > 0 asks 206.
  // out: true when the whole body reached the callback, httpStatus 0 on transport failure.
  static bool httpsGet(const char* host, const char* path, uint16_t port,
                       const char* caPem,
                       std::function<bool(const uint8_t*, size_t)> writeCallback,
                       int* httpStatus,
                       size_t rangeStart = 0,
                       size_t rangeEndInclusive = 0,
                       uint32_t budgetMs = 0,
                       bool* budgetCut = nullptr);

  // True while an httpsGet holds slot 1. A caller that retries on a
  // refusal waits this out instead of spending a try.
  static bool httpsBusy();

  // GNSS fix: CGNSPWR=1, wait, CGNSPWR=0, CFUN=1 in one call, since GNSS suspends LTE data.
  // Needs isModemAlive(). Cold fix up to ~60 s. out: true on a 2D/3D fix, outputs nullable.
  static bool gpsAcquireFix(uint32_t timeoutMs,
                            float* lat, float* lon,
                            float* alt = nullptr, float* speed = nullptr,
                            int* satsInView = nullptr, int* satsUsed = nullptr);

  // --- net.* helpers, wired into Net::CellularProvider. Each takes the AT bus, shell-task safe. ---

  // True when the modem is registered AND the data context (CNACT slot 0)
  // is active - the precondition for DNS / NTP / HTTPS over the modem.
  static bool dataLinkUp();

  // Close sockets and the data context (CNACT 0), modem stays registered, so a fallback-mode WiFi
  // return burns no data. Clears _started so a re-takeover re-walks tickActivation().
  static void dataLinkDown();

  // Best-effort lines via emit: operator, modem IP, signal quality, IMEI.
  static void netInfo(std::function<void(const char*)> emit);

  // Resolve host via AT+CDNSGIP into out (NUL-terminated, capped). Needs dataLinkUp().
  // out: true on success.
  static bool resolveHost(const char* host, char* out, size_t outLen);

  // Set the ESP32 clock from AT+CNTP and AT+CCLK?, for when WiFi SNTP never ran.
  // out: true on success.
  static bool ntpSync(const char* server, uint32_t timeoutMs);

private:
  static void initPMU();
  static bool wakeModem();
  // CFUN cycle, network mode, APN, CEREG/CGREG URCs, RF settle. Caller owns the AT bus.
  static void radioConfigure();
  // One registration read. out: 1 home/roaming, 0 searching, -1 denied. Caller owns bus and timeout.
  static int  pollRegistration();
  // Activate CNACT 0, falling back to gprsConnect(). Caller owns the AT bus. out: true when up.
  static bool activateBearer();
  static bool isRegistered();
  static void sampleSignalQuality();

  // Line AT helper over Serial1, caller holds ATGuard. in: cmd without "AT", expect, timeout,
  // per-line callback (nullable). out: 1 match, 0 timeout, -1 ERROR. URCs go to TinyGSM or their socket.
  static int  cellAT(const char* cmd, const char* expect, uint32_t timeoutMs,
                     std::function<void(const char*)> lineCallback);

  static bool isGprsConnectedRaw();

  static bool     _modemAlive;     // PMU + wakeModem ok (powerOn complete)
  static bool     _started;        // tickActivation() reached DONE (bearer up)
  static int      _signalQuality;
  static uint32_t _lastSignalSample;

  // AT-bus mutex. Lazy-initialised (xSemaphoreCreateRecursiveMutex)
  // on first ATGuard construction so static init order is irrelevant.
  static SemaphoreHandle_t _atMutex;
  static void atMutexInit();
};
