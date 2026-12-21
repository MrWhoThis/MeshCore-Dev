# Heltec V4 low-battery power-off and recovery

Repeater builds for the Heltec V4 (`heltec_v4_repeater`, `heltec_v4_tft_repeater`,
`heltec_v4_expansionkit_repeater`) switch themselves off when the battery runs low and start again
once it has recovered, without anyone pressing reset. It is the ESP32 counterpart of the RAK3401
power management in [nrf52_power_management.md](nrf52_power_management.md), and it is turned on by
the build flag `ESP32_LOW_BATTERY_SHUTDOWN`.

Single-cell Li-ion / LiPo only. Other chemistries need different levels.

## How it works

The ESP32-S3 has no voltage comparator that can wake it, so the sleeping board wakes on a timer
instead and reads the battery.

| When | What happens |
|---|---|
| Running | The battery is read every 30 s, the first time 30 s after boot. After **3 readings in a row below 3.30 V** the board goes to low-battery sleep. |
| Fresh start (power-on, reset button, brownout) | The battery is read before the radio, FEM and display are switched on. **Below 3.40 V** the board goes straight to low-battery sleep. |
| Low-battery sleep | Radio asleep, FEM LDO off, display/Vext off, GPS off, battery divider off. Every **5 minutes** the board wakes for about a second and reads the battery. It starts normally once the reading is **3.60 V or more**. |
| Quick repeat | If the board goes back to sleep within **10 minutes** of starting from low-battery sleep, the cell barely recovered, so the next restart waits for **3.90 V**. This stops a weak cell from cycling on and off, with an advert every cycle. |

Readings under 1 V mean no battery is fitted and never count.

The state that has to last through the sleep (reason, restart level, whether this run started from
low-battery sleep, the ADC multiplier) is kept in RTC memory. Power-on and any reset clear it.

`get pwrmgt.bootreason` shows the reset reason and, after a restart from low-battery sleep, why it
slept (`Low voltage` or `Boot protect`). `get pwrmgt.bootmv` shows the battery reading taken at
boot.

## Tuning

Every level is a define in `variants/heltec_v4/HeltecV4Board.h` and can be overridden from
`platformio.ini`:

| Define | Default |
|---|---|
| `LOWBATT_RUNTIME_MV` | 3300 |
| `LOWBATT_BOOT_MV` | 3400 |
| `LOWBATT_RESTART_MV` | 3600 |
| `LOWBATT_RESTART_HIGH_MV` | 3900 |
| `LOWBATT_QUICK_RESHUTDOWN_MS` | 10 minutes |
| `LOWBATT_SLEEP_CHECK_SECS` | 300 |
| `LOWBATT_CHECK_INTERVAL_MS` | 30000 |
| `LOWBATT_CHECK_COUNT` | 3 |

The levels are compared with the board's own battery reading, so calibrate it first: compare the
reported voltage with a meter and set `set adc.multiplier` if they differ. The multiplier only comes
from saved settings once the firmware has started; a fresh start below 3.40 V uses the default
multiplier for its first reading.

## Limits

- Each sleep check keeps the board awake for about 1.1 s (most of it the 1 s wait at the top of
  `setup()`).
- There is no USB detection on this board. On USB with a battery fitted, the charger normally keeps
  the reading above the levels.
- `heltec_v4_r8` boards use a different board class and are not covered.
