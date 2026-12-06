// thesada-fw - PowerManager.cpp
// SPDX-License-Identifier: GPL-3.0-only

#include <thesada_config.h>
#ifdef ENABLE_PMU
#include "PowerManager.h"
#include <Config.h>
#include <Log.h>
#include <EventBus.h>
#include <ModuleRegistry.h>
#include <MQTTClient.h>
#include <SleepManager.h>
#include <ups_policy.h>
#include "UpsMode.h"
#include <ArduinoJson.h>

#include <Wire.h>
#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>

static const char* TAG = "PowerManager";

// AXP2101 is on the internal board I2C bus (LILYGO T-SIM7080-S3).
// Wire1 is used so this bus does not share state with Wire (used by ADS1115).
static constexpr int PMU_SDA = 15;
static constexpr int PMU_SCL = 7;

static XPowersPMU _pmu;

bool     PowerManager::_pmuOk      = false;

static PmuReserve _reserve   = {};
static uint32_t   _resPollAt = 0;

// ---------------------------------------------------------------------------

// Initialize AXP2101 PMU, configure VBUS limits, charging, and ADC channels
void PowerManager::begin() {
  // PMU power config runs unconditionally on every boot.
  // These settings must be applied regardless of whether the heartbeat LED
  // is enabled - without them the AXP2101 will not accept VBUS from a dumb
  // USB charger or solar input and the board cannot power on without a PC.
  Wire1.begin(PMU_SDA, PMU_SCL);
  _pmuOk = _pmu.begin(Wire1, AXP2101_SLAVE_ADDRESS, PMU_SDA, PMU_SCL);

  if (_pmuOk) {
    // Why this boot (REG 0x20) and the last power-off (REG 0x21), raw and by
    // name. Read before anything clears them.
    uint8_t onSrc  = _pmu.getPowerOnSource();
    uint8_t offSrc = _pmu.getPowerOffSource();
    char onNames[96], offNames[96];
    Log::kvf(TAG, "power.pmu_boot on_src=0x%02x on=%s off_src=0x%02x off=%s vbus=%d",
             (unsigned)onSrc, pmuSrcNames(onSrc, PMU_ON_SRC_NAMES, onNames, sizeof(onNames)),
             (unsigned)offSrc, pmuSrcNames(offSrc, PMU_OFF_SRC_NAMES, offNames, sizeof(offNames)),
             _pmu.isVbusIn() ? 1 : 0);

    // Keep a cell reserve: fuel-gauge level (REG 0x1A[3:0], an IRQ that
    // loop() turns into a power-off) and VSYS power-down (REG 0x24[2:0]).
    uint8_t  oldPct = _pmu.getLowBatShutdownThreshold();
    uint16_t oldMv  = _pmu.getSysPowerDownVoltage();
    _pmu.setLowBatShutdownThreshold(PMU_SHUTDOWN_PCT);
    bool voffOk = _pmu.setSysPowerDownVoltage(PMU_VOFF_MV);
    Log::kvf(TAG, "power.pmu_reserve shutdown_pct=%u->%u voff_mv=%u->%u ok=%d",
             (unsigned)oldPct, (unsigned)_pmu.getLowBatShutdownThreshold(),
             (unsigned)oldMv, (unsigned)_pmu.getSysPowerDownVoltage(), voffOk ? 1 : 0);
    _pmu.enableIRQ(XPOWERS_AXP2101_WARNING_LEVEL1_IRQ);  // REG 0x40 bit 6

    // Accept VBUS from a dumb USB charger (no data lines / D+D- handshake).
    // Values from the official LILYGO T-SIM7080G examples (MIT licence).
    _pmu.setVbusVoltageLimit(XPOWERS_AXP2101_VBUS_VOL_LIM_4V36);
    _pmu.setVbusCurrentLimit(XPOWERS_AXP2101_VBUS_CUR_LIM_1500MA);

    // Disable TS pin measurement. The TS pin is a battery temperature sensor
    // input that is not connected on this board. If left enabled the PMU
    // treats the absent sensor as a fault and blocks charging.
    _pmu.disableTSPinMeasure();

    // Enable ADC channels for battery and supply monitoring.
    _pmu.enableBattVoltageMeasure();
    _pmu.enableVbusVoltageMeasure();
    _pmu.enableSystemVoltageMeasure();
    _pmu.enableBattDetection();

    _pmu.enableCellbatteryCharge();

    // Charging parameters from config (defaults: 300mA, 4.2V).
    JsonObject cfg = Config::get();
    int chgMa  = cfg["battery"]["charge_ma"]  | 300;
    float chgV = cfg["battery"]["charge_v"]   | 4.2f;

    // Map mA to nearest AXP2101 enum.
    uint8_t curIdx;
    if      (chgMa <= 0)    curIdx = XPOWERS_AXP2101_CHG_CUR_0MA;
    else if (chgMa <= 100)  curIdx = XPOWERS_AXP2101_CHG_CUR_100MA;
    else if (chgMa <= 125)  curIdx = XPOWERS_AXP2101_CHG_CUR_125MA;
    else if (chgMa <= 150)  curIdx = XPOWERS_AXP2101_CHG_CUR_150MA;
    else if (chgMa <= 175)  curIdx = XPOWERS_AXP2101_CHG_CUR_175MA;
    else if (chgMa <= 200)  curIdx = XPOWERS_AXP2101_CHG_CUR_200MA;
    else if (chgMa <= 300)  curIdx = XPOWERS_AXP2101_CHG_CUR_300MA;
    else if (chgMa <= 400)  curIdx = XPOWERS_AXP2101_CHG_CUR_400MA;
    else if (chgMa <= 500)  curIdx = XPOWERS_AXP2101_CHG_CUR_500MA;
    else if (chgMa <= 600)  curIdx = XPOWERS_AXP2101_CHG_CUR_600MA;
    else if (chgMa <= 700)  curIdx = XPOWERS_AXP2101_CHG_CUR_700MA;
    else if (chgMa <= 800)  curIdx = XPOWERS_AXP2101_CHG_CUR_800MA;
    else if (chgMa <= 900)  curIdx = XPOWERS_AXP2101_CHG_CUR_900MA;
    else                    curIdx = XPOWERS_AXP2101_CHG_CUR_1000MA;
    _pmu.setChargerConstantCurr(curIdx);

    // Map voltage to nearest AXP2101 enum.
    uint8_t volIdx;
    if      (chgV <= 4.0f)  volIdx = XPOWERS_AXP2101_CHG_VOL_4V;
    else if (chgV <= 4.1f)  volIdx = XPOWERS_AXP2101_CHG_VOL_4V1;
    else if (chgV <= 4.2f)  volIdx = XPOWERS_AXP2101_CHG_VOL_4V2;
    else if (chgV <= 4.35f) volIdx = XPOWERS_AXP2101_CHG_VOL_4V35;
    else                    volIdx = XPOWERS_AXP2101_CHG_VOL_4V4;
    _pmu.setChargeTargetVoltage(volIdx);

    Log::kvf(TAG, "power.pmu_ready charge_ma=%d cutoff_v=%.1f", chgMa, chgV);
  } else {
    Log::error(TAG, "power.pmu_init_failed");
  }

  // Charging LED - show hardware charge status if heartbeat not using the LED.
  JsonObject cfg = Config::get();
  int32_t hb_s = cfg["device"]["heartbeat_s"] | -1;
  if (hb_s < 0 && _pmuOk) {
    bool chargingLed = cfg["device"]["charging_led"] | true;
    if (chargingLed) {
      _pmu.setChargingLedMode(XPOWERS_CHG_LED_CTRL_CHG);
      Log::info(TAG, "power.led_mode mode=charging_indicator");
    } else {
      _pmu.setChargingLedMode(XPOWERS_CHG_LED_OFF);
    }
  }

  if (_pmuOk) {
    if (!SleepManager::addHold([]() { return _reserve.pending; })) {
      Log::error(TAG, "power.sleep_hold_failed reason=reserve");
    }
    UpsMode::begin();
  }
}

// ---------------------------------------------------------------------------

// Publish {"severity","code","message"} on <prefix>/alert, queued while offline.
void PowerManager::alert(const char* severity, const char* code, const char* message) {
  JsonDocument doc;
  doc["severity"] = severity;
  doc["code"]     = code;
  doc["message"]  = message;
  EventBus::publish("alert", doc.as<JsonObject>());
}

// Flush MQTT, release the IRQ line, then PMU off. Every rail but RTC drops.
// VBUS back during the flush cancels it.
static void reserveShutdown() {
  Log::kvfw(TAG, "power.reserve_shutdown pct=%d threshold=%u",
            PowerManager::getPercent(), (unsigned)PMU_SHUTDOWN_PCT);
  for (int i = 0; i < 20 && MQTTClient::connected(); i++) {
    MQTTClient::loop();
    delay(50);
  }
  if (_pmu.isVbusIn()) {
    Log::kvf(TAG, "power.reserve_cancel reason=vbus_back pct=%d", PowerManager::getPercent());
    _reserve = PmuReserve{};
    _pmu.clearIrqStatus();
    return;
  }
  // A held IRQ pin could power the chip straight back on (REG 0x20 bit 1).
  _pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
  _pmu.clearIrqStatus();
  delay(100);
  _pmu.shutdown();
}

// Poll REG 0x48 once a second. in: millis(). out: true while a power-off is pending.
static bool reservePoll(uint32_t now) {
  if (now - _resPollAt < UPS_POLL_MS) return _reserve.pending;
  _resPollAt = now;
  _pmu.getIrqStatus();
  const bool irq  = _pmu.isDropWarningLevel1Irq();
  const bool vbus = _pmu.isVbusIn();
  const bool was  = _reserve.pending;
  char msg[96];
  switch (pmuReserveStep(_reserve, irq, vbus, MQTTClient::connected(), now)) {
    case PMU_RES_CLEAR:
      if (was) Log::kvf(TAG, "power.reserve_cancel reason=vbus_back pct=%d", PowerManager::getPercent());
      _pmu.clearIrqStatus();  // RW1C, holds while SOC stays at the level
      break;
    case PMU_RES_ALERT: {
      int pct = PowerManager::getPercent();
      Log::kvfw(TAG, "power.reserve_reached pct=%d threshold=%u vbus=0",
                pct, (unsigned)PMU_SHUTDOWN_PCT);
      snprintf(msg, sizeof(msg), "Battery reserve reached at %d%%, powering off", pct);
      PowerManager::alert("crit", "power_reserve_shutdown", msg);
      UpsMode::persistBattery();
      JsonDocument doc;
      EventBus::publish("sensors.read", doc.to<JsonObject>());
      break;
    }
    case PMU_RES_SHUTDOWN:
      UpsMode::persistBattery();  // last retry of a failed save
      reserveShutdown();
      break;
    default:
      if (_reserve.pending) UpsMode::persistBattery();  // retries a failed save
      break;
  }
  return _reserve.pending;
}

// Act on the gauge reserve, then the UPS mode poll (no-op unless
// power.ups.enabled). A pending power-off holds the UPS sleep.
void PowerManager::loop() {
  if (!_pmuOk) return;
  if (reservePoll(millis())) return;
  UpsMode::loop();
}

// Turn the PMU charging LED on
void PowerManager::ledOn() {
  if (_pmuOk) _pmu.setChargingLedMode(XPOWERS_CHG_LED_ON);
}

// Turn the PMU charging LED off
void PowerManager::ledOff() {
  if (_pmuOk) _pmu.setChargingLedMode(XPOWERS_CHG_LED_OFF);
}

// ---------------------------------------------------------------------------

// Return true if the PMU was initialized successfully
bool PowerManager::isPmuOk() {
  return _pmuOk;
}

// Return true if a battery is physically connected
bool PowerManager::isBatteryPresent() {
  if (!_pmuOk) return false;
  return _pmu.isBatteryConnect();
}

// Return battery voltage in volts, or 0 if unavailable
float PowerManager::getVoltage() {
  if (!_pmuOk || !_pmu.isBatteryConnect()) return 0.0f;
  return _pmu.getBattVoltage() / 1000.0f;  // mV → V
}

// Return battery charge percentage, or -1 if unavailable
int PowerManager::getPercent() {
  if (!_pmuOk || !_pmu.isBatteryConnect()) return -1;
  return (int)_pmu.getBatteryPercent();
}

// Return true while VBUS (USB-C) is in and good: REG 0x00 bit 5, REG 0x01 bit 3 clear
bool PowerManager::vbusPresent() {
  if (!_pmuOk) return false;
  return _pmu.isVbusIn();
}

// Return true if the battery is currently charging
bool PowerManager::isCharging() {
  if (!_pmuOk) return false;
  return _pmu.isCharging();
}

#ifdef ENABLE_CELLULAR
// Configure modem Vcc (DC3=3.0V) and antenna rail (BLDO2=3.3V) on the
// SIM7080G. Returns false if PMU is not available.
//
// The delay between disable and enable is load-bearing: SIM7080 bulk
// capacitance holds Vcc above brownout, so a back-to-back disable/enable
// does NOT actually power-cycle the modem. Without the gap, any
// degraded modem-side state (URC routing wedged after CFUN=1,1 or
// long-running session) survives ESP32 resets indefinitely.
//
// Drop BLDO2 (antenna rail) alongside DC3 (modem core), and hold both
// off for 1000 ms. With a LiPo battery on the AXP2101 input, 200 ms is
// not always enough to clear modem internal state - bench observation
// after several hours of operation showed URC routing degraded even
// with cold-boot 200 ms cycles. Deeper cycle aims to make the firmware-
// only recovery match a physical battery+switch flip.
bool PowerManager::setModemRails() {
  if (!_pmuOk) return false;
  _pmu.disableBLDO2();
  _pmu.disableDC3();
  delay(1000);
  _pmu.setDC3Voltage(3000);
  _pmu.enableDC3();
  _pmu.setBLDO2Voltage(3300);
  _pmu.enableBLDO2();
  _pmu.disableTSPinMeasure();
  return true;
}

// Hardware-reset the modem by dropping DC3 + BLDO2 for 1000 ms, then
// re-enabling at the original voltages. Non-destructive replacement
// for `+CFUN=1,1` when the modem AT bus is wedged or URC routing has
// degraded. TS-pin config is not touched.
//
// AXP2101 disable*() clears the configured target voltage, so we must
// re-program 3000 mV (DC3) and 3300 mV (BLDO2) before enabling or the
// rails come up at the chip default and the SIM7080 fails to wake on
// AT. Bench-observed: a runtime reset timed out on AT probe because
// the rail came back at the wrong voltage.
bool PowerManager::resetModem() {
  if (!_pmuOk) return false;
  _pmu.disableBLDO2();
  _pmu.disableDC3();
  delay(1000);
  _pmu.setDC3Voltage(3000);
  _pmu.enableDC3();
  _pmu.setBLDO2Voltage(3300);
  _pmu.enableBLDO2();
  return true;
}

// Cut DC3 + BLDO2 so the modem draws nothing through a deep sleep. The next
// boot's setModemRails() brings it back up from scratch.
bool PowerManager::modemRailsOff() {
  if (!_pmuOk) return false;
  _pmu.disableBLDO2();
  _pmu.disableDC3();
  return true;
}
#endif // ENABLE_CELLULAR

// Module wrapper for self-registration
class PowerManagerModule : public Module {
public:
  // Delegate to static PowerManager::begin
  void begin() override { PowerManager::begin(); }
  // Delegate to static PowerManager::loop
  void loop() override { PowerManager::loop(); }
  // Return module name
  const char* name() override { return "PowerManager"; }
  const char* configKey() override { return "power"; }
  bool coreModule() override { return true; }
  // Report PMU and battery status
  void status(const ShellOutput& out) override {
    char line[96];
    snprintf(line, sizeof(line), "pmu=%s  batt=%s  vbus=%s  ups=%s",
             PowerManager::isPmuOk() ? "ok" : "fail",
             PowerManager::isBatteryPresent() ? "yes" : "no",
             PowerManager::vbusPresent() ? "yes" : "no",
             UpsMode::stateName());
    out(line);
  }
  // Run PMU self-test
  void selftest(const ShellOutput& out) override {
    if (!PowerManager::isPmuOk()) { out("[WARN] PMU not available"); return; }
    out("[PASS] PMU ok");
  }
};

MODULE_REGISTER(PowerManagerModule, PRIORITY_POWER)

#endif // ENABLE_PMU
