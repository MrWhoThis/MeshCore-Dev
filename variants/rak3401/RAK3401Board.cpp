#include <Arduino.h>
#include <Wire.h>

#include "RAK3401Board.h"
#include "OnboardRadioSleep.h"

#ifdef NRF52_POWER_MANAGEMENT
// Static configuration for power management
// Values set in variant.h defines
const PowerMgtConfig power_config = {
  .lpcomp_ain_channel = PWRMGT_LPCOMP_AIN,
  .lpcomp_refsel = PWRMGT_LPCOMP_REFSEL,
  .voltage_bootlock = PWRMGT_VOLTAGE_BOOTLOCK
};

void RAK3401Board::initiateShutdown(uint8_t reason) {
  // Disable SKY66122 FEM (CSD+CPS LOW = shutdown, <1 uA)
  digitalWrite(SX126X_POWER_EN, LOW);

  // Disable 3V3 switched peripherals and 5V boost
  digitalWrite(PIN_3V3_EN, LOW);

  if (reason == SHUTDOWN_REASON_LOW_VOLTAGE ||
      reason == SHUTDOWN_REASON_BOOT_PROTECT) {
    // Woke from a low-battery shutdown and running low again soon after? The cell barely recovered,
    // so wait for the higher level this time instead of cycling on and off at the normal one.
    uint8_t prev = getShutdownReason();
    bool quick_repeat = (getResetReason() & POWER_RESETREAS_LPCOMP_Msk) &&
                        (prev == SHUTDOWN_REASON_LOW_VOLTAGE || prev == SHUTDOWN_REASON_BOOT_PROTECT) &&
                        millis() < PWRMGT_QUICK_RESHUTDOWN_MS;
    uint8_t refsel = quick_repeat ? PWRMGT_LPCOMP_REFSEL_FALLBACK : power_config.lpcomp_refsel;
    configureVoltageWake(power_config.lpcomp_ain_channel, refsel);

    // Already above the wake level? Then no upward crossing can follow, so arm the higher level
    if (refsel != PWRMGT_LPCOMP_REFSEL_FALLBACK) {
      NRF_LPCOMP->TASKS_SAMPLE = 1;
      delayMicroseconds(50);
      if (NRF_LPCOMP->RESULT == LPCOMP_RESULT_RESULT_Above) {
        configureVoltageWake(power_config.lpcomp_ain_channel, PWRMGT_LPCOMP_REFSEL_FALLBACK);
      }
    }
  }

  enterSystemOff(reason);
}

// Switch off before the battery gets low enough to freeze the chip
void RAK3401Board::checkRuntimeVoltage() {
  if (millis() - last_voltage_check < 30000) return;
  last_voltage_check = millis();

  // USB power and readings under 1 V don't count, same as the boot check
  uint16_t mv = getBattMilliVolts();
  bool low = !isExternalPowered() && mv > 1000 && mv < PWRMGT_VOLTAGE_RUNTIME;
  low_voltage_count = low ? low_voltage_count + 1 : 0;

  if (low_voltage_count >= 3) {   // 3 in a row, so a dip during a transmit doesn't count
    shutdownPeripherals();        // the radio and GPS would keep drawing power otherwise
    initiateShutdown(SHUTDOWN_REASON_LOW_VOLTAGE);
  }
}
#endif

void RAK3401Board::loop() {
  NRF52BoardDCDC::loop();   // feeds the watchdog
#ifdef NRF52_POWER_MANAGEMENT
  checkRuntimeVoltage();
#endif
}

void RAK3401Board::begin() {
  NRF52BoardDCDC::begin();
  // Voltage protection can enter SYSTEMOFF before radio_init() is reached.
  rak3401::sleepOnboardRadio();
  pinMode(PIN_VBAT_READ, INPUT);
#ifdef PIN_USER_BTN
  pinMode(PIN_USER_BTN, INPUT_PULLUP);
#endif

#ifdef PIN_USER_BTN_ANA
  pinMode(PIN_USER_BTN_ANA, INPUT_PULLUP);
#endif

#if defined(PIN_BOARD_SDA) && defined(PIN_BOARD_SCL)
  Wire.setPins(PIN_BOARD_SDA, PIN_BOARD_SCL);
#endif

  Wire.begin();

  // PIN_3V3_EN (WB_IO2, P0.34) controls the 3V3_S switched peripheral rail
  // AND the 5V boost regulator (U5) on the RAK13302 that powers the SKY66122 PA.
  // Must stay HIGH during radio operation — do not toggle for power saving.
  pinMode(PIN_3V3_EN, OUTPUT);

  // Enable SKY66122-11 FEM on the RAK13302 module.
  // CSD and CPS are tied together on the RAK13302 PCB, routed to IO3 (P0.21).
  // HIGH = FEM active (LNA for RX, PA path available for TX).
  // TX/RX switching (CTX) is handled by SX1262 DIO2 via SetDIO2AsRfSwitchCtrl.
  pinMode(SX126X_POWER_EN, OUTPUT);
#ifdef NRF52_POWER_MANAGEMENT
  // Boot voltage protection check (may not return if voltage too low).
  // Both pins must be outputs first so a shutdown can drive them low, and the reading is taken
  // before the 5V boost starts: its inrush can pull a weak cell under the boot level for a moment.
  digitalWrite(PIN_3V3_EN, LOW);
  digitalWrite(SX126X_POWER_EN, LOW);
  checkBootVoltage(&power_config);
#endif
  digitalWrite(PIN_3V3_EN, HIGH);
  digitalWrite(SX126X_POWER_EN, HIGH);
  delay(1);  // SKY66122 turn-on settling time (tON = 3us typ)
}
