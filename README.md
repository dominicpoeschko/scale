# scale

Firmware for a four-load-cell kitchen scale (loads up to 5..10 kg) with an e-paper
display, on an ATSAMD21G17L (128 KiB flash, 16 KiB RAM) and the Kvasir SDK.

## Hardware

| What | Where |
| --- | --- |
| AD7124 24-bit ADC, four bridges on AIN1/AIN0, AIN3/AIN2, AIN5/AIN4, AIN7/AIN6 | sercom1 SPI (PA16 MISO, PA18 MOSI, PA19 SCK), CS PA17 |
| SSD1680 2.9" e-paper panel, 296 x 128 landscape | sercom0 SPI (PA11 MOSI, PA9 SCK, PA10 CS), BUSY PA5, RST PA6, D/C PA7 |
| Button | PA2, on EIC |
| Power latch (`pwr_hold`) | PA3: set at start-up, cleared to switch off |
| LED | PA21, on while the scale is; out as soon as OFF is on the display |
| Battery voltage, halved | PB3 (AIN11), a modification: 100 k from the switched battery (C7, upper end) to U1 pin 48, from there 100 k and 100 nF to GND (C6, left end). Without it the battery symbol stays away |
| UART, transmit only, 921600 8N1 | sercom3, PA22 |

The load cells are 4-wire full bridges (connector pin 1 excitation, pins 2/3 the bridge
output through a 10 k / 10 nF filter, pin 4 the return). Excitation, AVDD and REFIN1+ are
all the same 2.94 V (LT3045), and the return is REFIN1- switched by the ADC's PDSW, so the
measurement is ratiometric. The ADC runs its four channels in sequence with the post
filter at 16.67 SPS, gain 8. The board is
[scale_hw](https://github.com/dominicpoeschko/scale_hw) (KiCad).

## Using it

- **Switching on**: the button starts the regulator; the firmware latches the supply and
  ignores that first press.
- **Short press**: a full panel refresh and a new tara. The panel shows TARE until the
  cells have given a full window of rounds (16, about four seconds) *and* the scale has
  stood still for as long; then zero. A scale that never stands still is tared after 15 s
  with what it has.
- **Hold**: after a second the panel shows OFF. Let go within two more seconds and the
  scale switches off: it runs on for three seconds, puts the panel to sleep and lets go of the
  supply. A click before that switches it on again, with a new tara. E-paper
  keeps OFF without power.
- **Auto-off**: three minutes without a press or a change of the reading.
- **Hold longer** (more than three seconds in all): calibration, below.
- **From the PC**, through the debugger: `just calibrate --help`. It guides through a calibration
  with known weights, checks how well the scale repeats (`runs`), shows what each foot carries
  (`feet`) and keeps the scale from switching off (`hold`, ten minutes at a time).

The reading is the sum of the four cells in grams, shown in whole grams from -9999 to 9999
(10 kg). It follows a load within two rounds (half a second) and is smoothed while it holds
still; the shown number moves only when the value is more than 0.2 g past the rounding
boundary, so it is never a whole gram off and does not flicker at x.5. An empty, still
scale tracks its zero (at most 0.5 g/s, below 1 g), which takes out drift with temperature.

What else the panel can show:

| Screen | Meaning |
| --- | --- |
| `----` | overload: a cell at the end of the ADC's range, or more than the display has digits for |
| the battery at the top right | three bars from 2.6 V, two from 2.4 V, one from 2.2 V, for two alkaline AA cells (`src/Battery.hpp`): a rough estimate; `battery low` below that, about a fifth is left |
| `not calibrated` under the reading | flash holds no (believable) calibration; the placeholder factors are in use |
| `Err` / `adc` | no conversions for 5 s. Goes away by itself when the ADC is back |
| `Err` / `cal` | the four calibration loads did not tell the cells apart; the old factors are kept. Short press leaves it |

### Calibration

A load over one corner does not rest on that corner's cell alone -- the platform spreads
it over all four -- so the four factors are solved together from four placements
(`Scale::solveCorners`), not one cell at a time.

1. Empty the scale, hold the button for more than three seconds, let go. The table shows
   per cell the raw code, its mean, the tara offset and the factor x 1e6, and the scale
   takes a new zero (`empty the scale: wait`).
2. Put the calibration load (`Scale::CalibrationLoad`, 500 g) over the marked corner. When
   the scale has stood still for a full window the status turns from
   `load the corner: wait` to `press: ok`; a short press then takes the corner. A press
   before that, or without a load, does nothing.
3. After the fourth corner the factors are computed, checked for plausibility and written
   to flash. Loads that were not moved between presses give `Err cal`.

**Calibration factors** are grams per ADC count. The measurement is ratiometric, so a code
is 2^23 x gain 8 x S x m / FS (S a cell's sensitivity, FS its capacity): kitchen cells of
2.5..5 kg at 1..2 mV/V give around 0.02..0.07 g per count. The 0.0027 the firmware starts
with before the first calibration is a placeholder; calibrate once after flashing. What a cell
reads with its factor is then straightened (`Scale::cellCurve`): the cells give slightly more per
gram the more they carry. Factors and curve belong together: after a change of the curve,
calibrate again.

**UART**: one CSV line per ADC round,
`nanoseconds since boot,code0,code1,code2,code3,missed`, for logging a load test on a PC.
`missed` counts conversions the loop did not fetch in time. `build/host/replay_csv
recording.csv [f0 f1 f2 f3]` runs such a recording through the firmware's own logic and
prints what the scale would have shown, with the noise of the reading: the way to tune
the filter constants in `Scale.hpp` or to compare ADC filter settings.

## Building

```
just test          # host: every screen to BMP (build/host/frames), layout checks, a CSV replay, static_asserts
just build-all     # firmware: debug, release, release_log, sanitize - warning-free
just flash debug
just log debug
```

The sibling checkouts it needs: `Kvasir_SDK`, `chip_atsamd21`, `kvasir_devices`, `gfx`
(see the justfile header for overriding them).

## Source

| File | What |
| --- | --- |
| `src/HWConfig.hpp` | clock, pins, SPI and UART configs, the start-up pin states |
| `src/ApplicationConfig.hpp` | the peripherals, the ADC config, the panel, the Startup list |
| `src/main.cpp` | the wiring: ADC, button and clock into the controller, its actions onto the hardware |
| `src/Battery.hpp`, `src/BatteryAdc.hpp` | the bars from the voltage (SDK-free), and the MCU's own ADC that measures it |
| `src/Controller.hpp` | what the scale does: modes, the button, tara, calibration, power, faults (SDK-free) |
| `src/Scale.hpp` | load cells to a reading: means, tara, zero tracking, the corner solve (SDK-free) |
| `src/Filters.hpp` | moving average, the adaptive filter, the stable rounded reading (SDK-free) |
| `src/View.hpp` | modes, faults and what a screen shows (SDK-free) |
| `src/Screens.hpp` | the screens as functions of a `View` (SDK-free, gfx) |
| `src/Telemetry.hpp` | the UART CSV line (SDK-free) |
| `src/Fonts.hpp`, `cmake/fonts.cmake` | the two faces, shared with the host build |
| `host/` | the host build: the screens rendered, a recorded CSV replayed |

The drivers are shared: the AD7124 is `kvasir_devices/src/kvasir/Devices/SPI/chips/Ad7124.hpp`
(on the chip-description engine over the queued SERCOM SPI master since 2026-09-26), the panel
`kvasir_devices/src/kvasir/Devices/Display/Ssd1680.hpp` (in gfx until the same day). The SDK-free headers carry their tests as
`static_assert`s, so they are checked by every build, host and target.

## License

MIT, see [LICENSE](LICENSE).
