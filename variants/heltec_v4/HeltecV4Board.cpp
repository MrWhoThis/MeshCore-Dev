#include "HeltecV4Board.h"

#ifdef ESP32_LOW_BATTERY_SHUTDOWN
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

// Kept in RTC memory: survives deep sleep, cleared by power-on and by any other reset.
#define LOWBATT_MAGIC 0x4C424154   // 'LBAT'
#define LOWBATT_FROM_BOOT     0    // fresh start, before the radio is set up
#define LOWBATT_FROM_SLEEP    1    // a sleep check found the battery still low
#define LOWBATT_FROM_RUNNING  2    // the running repeater hit the cut-off
static RTC_DATA_ATTR uint32_t lb_magic = 0;
static RTC_DATA_ATTR uint8_t lb_reason = SHUTDOWN_REASON_NONE;  // why the board went to low-battery sleep
static RTC_DATA_ATTR uint16_t lb_restart_mv = 0;   // level needed to start again, 0 = not in low-battery sleep
static RTC_DATA_ATTR uint8_t lb_recovered = 0;     // this run started from low-battery sleep
static RTC_DATA_ATTR float lb_adc_mult = 0.0f;     // last multiplier set, so sleep checks read like the running board
#endif

bool HeltecV4Board::setAdcMultiplier(float multiplier) {
  if (multiplier == 0.0f) {
    adc_mult = ADC_MULTIPLIER;
  } else {
    adc_mult = multiplier;
  }
#ifdef ESP32_LOW_BATTERY_SHUTDOWN
  lb_adc_mult = adc_mult;
#endif
  return true;
}

void HeltecV4Board::begin() {
    ESP32Board::begin();

#ifdef ESP32_LOW_BATTERY_SHUTDOWN
    // Before the FEM, display and radio are switched on. Does not return if the battery is too low.
    lowBattBootCheck();
#endif

    pinMode(PIN_ADC_CTRL, OUTPUT);
    digitalWrite(PIN_ADC_CTRL, LOW); // Initially inactive

    loRaFEMControl.init();

    periph_power.begin();
    esp_reset_reason_t reason = esp_reset_reason();
    if (reason == ESP_RST_DEEPSLEEP) {
      long wakeup_source = esp_sleep_get_ext1_wakeup_status();
      if (wakeup_source & (1 << P_LORA_DIO_1)) {  // received a LoRa packet (while in deep sleep)
        startup_reason = BD_STARTUP_RX_PACKET;
    }

      rtc_gpio_hold_dis((gpio_num_t)P_LORA_NSS);
      rtc_gpio_deinit((gpio_num_t)P_LORA_DIO_1);
    }
  }

  void HeltecV4Board::onBeforeTransmit(void) {
    digitalWrite(P_LORA_TX_LED, HIGH);   // turn TX LED on
    loRaFEMControl.setTxModeEnable();
  }

  void HeltecV4Board::onAfterTransmit(void) {
    digitalWrite(P_LORA_TX_LED, LOW);   // turn TX LED off
    loRaFEMControl.setRxModeEnable();
  }

  void HeltecV4Board::powerOff() {
    // Turn off PA
    digitalWrite(P_LORA_PA_POWER, LOW);
    rtc_gpio_hold_en((gpio_num_t)P_LORA_PA_POWER);

    ESP32Board::powerOff();
  }

  uint16_t HeltecV4Board::getBattMilliVolts()  {
    analogReadResolution(10);
    digitalWrite(PIN_ADC_CTRL, HIGH);
    delay(10);
    uint32_t raw = 0;
    for (int i = 0; i < 8; i++) {
      raw += analogRead(PIN_VBAT_READ);
    }
    raw = raw / 8;

    digitalWrite(PIN_ADC_CTRL, LOW);

    return (adc_mult * (3.3 / 1024.0) * raw) * 1000;
  }

  const char* HeltecV4Board::getManufacturerName() const {
#ifdef HELTEC_LORA_V4_TFT
    return loRaFEMControl.getFEMType() == KCT8103L_PA ? "Heltec V4.3 TFT" : "Heltec V4 TFT";
#else
    return loRaFEMControl.getFEMType() == KCT8103L_PA ? "Heltec V4.3 OLED" : "Heltec V4 OLED";
#endif
  }

  bool HeltecV4Board::setLoRaFemLnaEnabled(bool enable) {
    if (!loRaFEMControl.isLnaCanControl()) {
      return false;
    }

    loRaFEMControl.setLNAEnable(enable);
    loRaFEMControl.setRxModeEnable();
    return true;
  }

  bool HeltecV4Board::isLoRaFemLnaEnabled() const {
    return loRaFEMControl.isLNAEnabled();
  }

void HeltecV4Board::attachDynamicPrefs(KeyValueStore* prefs) {
  _prefs = prefs;

  char radio_fem_rxgain[8] = { 0 };
  _prefs->getByKey("fem_rxgain", radio_fem_rxgain, 7);  // get initial values

  setLoRaFemLnaEnabled(strcmp(radio_fem_rxgain, "1") == 0);
}

bool HeltecV4Board::handleCommand(const char* command, uint32_t sender_timestamp, char* reply) {
  if (strcmp(command, "get radio.fem.rxgain") == 0) {
    if (!loRaFEMControl.isLnaCanControl()) {
      strcpy(reply, "Error: unsupported");
    } else {
      sprintf(reply, "> %s", isLoRaFemLnaEnabled() ? "on" : "off");
    }
    return true;
  }
  if (memcmp(command, "set radio.fem.rxgain ", 21) == 0) {
    if (!loRaFEMControl.isLnaCanControl()) {
      strcpy(reply, "Error: unsupported");
    } else if (memcmp(&command[21], "on", 2) == 0) {
      if (setLoRaFemLnaEnabled(true)) {
        if (_prefs) _prefs->setByKey("fem_rxgain", "1");
        strcpy(reply, "OK - LoRa FEM RX gain on");
      } else {
        strcpy(reply, "Error: failed to apply LoRa FEM RX gain");
      }
    } else if (memcmp(&command[21], "off", 3) == 0) {
      if (setLoRaFemLnaEnabled(false)) {
        if (_prefs) _prefs->setByKey("fem_rxgain", "0");
        strcpy(reply, "OK - LoRa FEM RX gain off");
      } else {
        strcpy(reply, "Error: failed to apply LoRa FEM RX gain");
      }
    } else {
      strcpy(reply, "Error: state must be on or off");
    }
    return true;
  }

  return false; // not handled
}

#ifdef ESP32_LOW_BATTERY_SHUTDOWN

// Rails and switches that the sleeping board should keep off. The pads are held through deep sleep
// by gpio_deep_sleep_hold_en(), which is released again at the next boot.
void HeltecV4Board::driveRailsOff() {
  pinMode(PIN_ADC_CTRL, OUTPUT);
  digitalWrite(PIN_ADC_CTRL, LOW);      // battery divider off
  pinMode(PIN_VEXT_EN, OUTPUT);
  digitalWrite(PIN_VEXT_EN, !PIN_VEXT_EN_ACTIVE);   // display (and Vext header) off
#ifdef PIN_GPS_EN
  pinMode(PIN_GPS_EN, OUTPUT);
  digitalWrite(PIN_GPS_EN, !PIN_GPS_EN_ACTIVE);     // GPS off
#endif
#ifdef P_LORA_TX_LED
  digitalWrite(P_LORA_TX_LED, LOW);
#endif
}

// Put the SX1262 to sleep before RadioLib has started (cold boot): after power-on it sits in standby
// and draws about 0.6 mA. SPI mode 0, bit-banged: SetSleep (0x84) with cold start (0x00).
void HeltecV4Board::sx1262SleepRaw() {
  rtc_gpio_hold_dis((gpio_num_t)P_LORA_NSS);
  pinMode(P_LORA_NSS, OUTPUT);
  digitalWrite(P_LORA_NSS, HIGH);
  pinMode(P_LORA_SCLK, OUTPUT);
  digitalWrite(P_LORA_SCLK, LOW);
  pinMode(P_LORA_MOSI, OUTPUT);
  pinMode(P_LORA_BUSY, INPUT);

  digitalWrite(P_LORA_NSS, LOW);   // also wakes the chip if it was asleep
  uint32_t start = millis();
  while (digitalRead(P_LORA_BUSY) == HIGH && millis() - start < 20) { }

  const uint8_t cmd[2] = { 0x84, 0x00 };
  for (uint8_t b : cmd) {
    for (int i = 7; i >= 0; i--) {
      digitalWrite(P_LORA_MOSI, (b >> i) & 1);
      delayMicroseconds(2);
      digitalWrite(P_LORA_SCLK, HIGH);
      delayMicroseconds(2);
      digitalWrite(P_LORA_SCLK, LOW);
    }
  }
  digitalWrite(P_LORA_NSS, HIGH);
  delay(1);
  rtc_gpio_hold_en((gpio_num_t)P_LORA_NSS);   // NSS must stay high or the chip wakes up
}

void HeltecV4Board::lowBattBootCheck() {
  bool woke = esp_reset_reason() == ESP_RST_DEEPSLEEP;
  bool from_lowbatt_sleep = woke && lb_magic == LOWBATT_MAGIC && lb_restart_mv != 0;
  if (woke && lb_adc_mult > 0.0f) adc_mult = lb_adc_mult;   // keep the calibrated multiplier between checks

  gpio_deep_sleep_hold_dis();
  driveRailsOff();

  uint16_t mv = getBattMilliVolts();
  boot_mv = mv;
  bool on_battery = mv > LOWBATT_NO_BATTERY_MV;

  if (from_lowbatt_sleep) {
    if (on_battery && mv < lb_restart_mv) {
      enterLowBattSleep(lb_reason, mv, lb_restart_mv, LOWBATT_FROM_SLEEP);   // still low, sleep again
    }
    Serial.printf("Low battery: recovered at %u mV, starting\n", (unsigned)mv);
    prev_shutdown_reason = lb_reason;
    lb_recovered = 1;
    lb_restart_mv = 0;
    return;
  }

  lb_recovered = 0;
  if (on_battery && mv < LOWBATT_BOOT_MV) {
    enterLowBattSleep(SHUTDOWN_REASON_BOOT_PROTECT, mv, LOWBATT_RESTART_MV, LOWBATT_FROM_BOOT);
  }
}

void HeltecV4Board::enterLowBattSleep(uint8_t reason, uint16_t mv, uint16_t restart_mv, uint8_t from) {
  lb_magic = LOWBATT_MAGIC;
  lb_reason = reason;
  lb_restart_mv = restart_mv;
  lb_recovered = 0;
  lb_adc_mult = adc_mult;

  Serial.printf("Low battery: %u mV, sleeping until %u mV (checking every %u s)\n",
                (unsigned)mv, (unsigned)restart_mv, (unsigned)LOWBATT_SLEEP_CHECK_SECS);

  if (from == LOWBATT_FROM_RUNNING) {
    // Same as powerOff(), with a timer wake: FEM to sleep, then its LDO off and held off
    loRaFEMControl.setSleepModeEnable();
    digitalWrite(P_LORA_PA_POWER, LOW);
    rtc_gpio_hold_en((gpio_num_t)P_LORA_PA_POWER);
    driveRailsOff();
    gpio_deep_sleep_hold_en();
    enterDeepSleep(LOWBATT_SLEEP_CHECK_SECS);   // display off, radio sleep, GPS stop; does not return
  }

  // Early boot: nothing else is running yet.
  if (from != LOWBATT_FROM_SLEEP) {
    // Fresh start: the FEM LDO and the radio are in their power-on state. After a sleep check
    // both are still held off from the last sleep, so there is nothing to do.
    pinMode(P_LORA_PA_POWER, OUTPUT);
    digitalWrite(P_LORA_PA_POWER, LOW);
    rtc_gpio_hold_en((gpio_num_t)P_LORA_PA_POWER);
    sx1262SleepRaw();
  }
  driveRailsOff();
  gpio_deep_sleep_hold_en();

  Serial.flush();
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_timer_wakeup((uint64_t)LOWBATT_SLEEP_CHECK_SECS * 1000000ULL);
  esp_deep_sleep_start();   // does not return
}

// Every LOWBATT_CHECK_INTERVAL_MS while running; first reading 30 s after boot.
void HeltecV4Board::loop() {
  if (millis() - last_batt_check < LOWBATT_CHECK_INTERVAL_MS) return;
  last_batt_check = millis();

  uint16_t mv = getBattMilliVolts();
  bool low = mv > LOWBATT_NO_BATTERY_MV && mv < LOWBATT_RUNTIME_MV;
  low_batt_count = low ? low_batt_count + 1 : 0;

  if (low_batt_count >= LOWBATT_CHECK_COUNT) {
    bool quick_repeat = lb_recovered && millis() < LOWBATT_QUICK_RESHUTDOWN_MS;
    enterLowBattSleep(SHUTDOWN_REASON_LOW_VOLTAGE, mv,
                      quick_repeat ? LOWBATT_RESTART_HIGH_MV : LOWBATT_RESTART_MV, LOWBATT_FROM_RUNNING);
  }
}

const char* HeltecV4Board::getShutdownReasonString(uint8_t reason) {
  switch (reason) {
    case SHUTDOWN_REASON_NONE:         return "None";
    case SHUTDOWN_REASON_LOW_VOLTAGE:  return "Low voltage";
    case SHUTDOWN_REASON_BOOT_PROTECT: return "Boot protect";
    case SHUTDOWN_REASON_USER:         return "User";
    default:                           return "Unknown";
  }
}

#endif
