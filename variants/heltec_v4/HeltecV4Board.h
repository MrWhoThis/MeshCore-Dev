#pragma once

#include <Arduino.h>
#include <helpers/RefCountedDigitalPin.h>
#include <helpers/ESP32Board.h>
#include "LoRaFEMControl.h"

#ifndef ADC_MULTIPLIER
  #define ADC_MULTIPLIER 5.42
#endif

#ifdef ESP32_LOW_BATTERY_SHUTDOWN
  // Low-battery power-off and recovery. The ESP32-S3 has no voltage comparator that can wake it,
  // so the board sleeps with everything off and wakes on a timer to read the battery.
  #ifndef LOWBATT_RUNTIME_MV
    #define LOWBATT_RUNTIME_MV       3300   // switch off after LOWBATT_CHECK_COUNT readings in a row below this
  #endif
  #ifndef LOWBATT_BOOT_MV
    #define LOWBATT_BOOT_MV          3400   // a fresh start (power-on, reset) below this goes straight to sleep
  #endif
  #ifndef LOWBATT_RESTART_MV
    #define LOWBATT_RESTART_MV       3600   // start again from low-battery sleep at or above this
  #endif
  #ifndef LOWBATT_RESTART_HIGH_MV
    #define LOWBATT_RESTART_HIGH_MV  3900   // restart level after a quick repeat (see below)
  #endif
  #ifndef LOWBATT_QUICK_RESHUTDOWN_MS
    // Switching off this soon after restarting from low-battery sleep means the cell barely recovered,
    // so the next restart waits for LOWBATT_RESTART_HIGH_MV instead of cycling on and off.
    #define LOWBATT_QUICK_RESHUTDOWN_MS (10UL * 60 * 1000)
  #endif
  #ifndef LOWBATT_SLEEP_CHECK_SECS
    #define LOWBATT_SLEEP_CHECK_SECS 300    // how often the sleeping board wakes to read the battery
  #endif
  #ifndef LOWBATT_CHECK_INTERVAL_MS
    #define LOWBATT_CHECK_INTERVAL_MS 30000 // time between readings while running
  #endif
  #ifndef LOWBATT_CHECK_COUNT
    #define LOWBATT_CHECK_COUNT      3      // readings in a row, so a dip during a transmit doesn't count
  #endif
  #define LOWBATT_NO_BATTERY_MV      1000   // readings under this mean no battery fitted, and don't count

  static_assert(LOWBATT_RUNTIME_MV < LOWBATT_BOOT_MV, "boot level must be above the runtime cut-off");
  static_assert(LOWBATT_BOOT_MV <= LOWBATT_RESTART_MV, "restart level must not be below the boot level");
  static_assert(LOWBATT_RESTART_MV <= LOWBATT_RESTART_HIGH_MV, "high restart level must not be below the normal one");

  // Same codes as the nRF52 boards, so "get pwrmgt.bootreason" reads the same everywhere
  #ifndef SHUTDOWN_REASON_NONE
    #define SHUTDOWN_REASON_NONE          0x00
    #define SHUTDOWN_REASON_LOW_VOLTAGE   0x4C  // 'L' - Runtime low voltage threshold
    #define SHUTDOWN_REASON_USER          0x55  // 'U' - User requested powerOff()
    #define SHUTDOWN_REASON_BOOT_PROTECT  0x42  // 'B' - Boot voltage protection
  #endif
#endif

class HeltecV4Board : public ESP32Board {
  KeyValueStore* _prefs = NULL;

  bool setLoRaFemLnaEnabled(bool enable);
  bool isLoRaFemLnaEnabled() const;

protected:
  float adc_mult = ADC_MULTIPLIER;

#ifdef ESP32_LOW_BATTERY_SHUTDOWN
  uint32_t last_batt_check = 0;
  uint8_t low_batt_count = 0;
  uint16_t boot_mv = 0;
  uint8_t prev_shutdown_reason = SHUTDOWN_REASON_NONE;

  void lowBattBootCheck();
  void enterLowBattSleep(uint8_t reason, uint16_t mv, uint16_t restart_mv, uint8_t from);
  static void sx1262SleepRaw();
  static void driveRailsOff();
#endif

public:
  RefCountedDigitalPin periph_power;
  LoRaFEMControl loRaFEMControl;
  HeltecV4Board() : periph_power(PIN_VEXT_EN,PIN_VEXT_EN_ACTIVE) { }

  void begin();
  void attachDynamicPrefs(KeyValueStore* prefs);
  bool handleCommand(const char* command, uint32_t sender_timestamp, char* reply) override;

  void onBeforeTransmit(void) override;
  void onAfterTransmit(void) override;
  void powerOff() override;
  uint16_t getBattMilliVolts() override;
  bool setAdcMultiplier(float multiplier) override;
  float getAdcMultiplier() const override { return adc_mult; }
  const char* getManufacturerName() const override;

#ifdef ESP32_LOW_BATTERY_SHUTDOWN
  void loop() override;
  uint16_t getBootVoltage() override { return boot_mv; }
  uint8_t getShutdownReason() const override { return prev_shutdown_reason; }
  const char* getShutdownReasonString(uint8_t reason) override;
#endif
};
