# scale: notes for Claude

The scale firmware (ATSAMD21, src/). Read kvasir_work/CLAUDE.md first; this file holds what is true here only.

## Fatal paths

- **A panic or a fault powers the scale off - on purpose** (dominic, 2026-10-19): its safe state
  (`HW::PinConfig::safeState`, `Hook::SafeState`, the image's `Panic::FatalStartReaction`) releases `pwr_hold`, and
  every fatal path runs it first. Off is the safe state; a person switches it on again - a stated exception to "every
  error recovers by itself" (kvasir_work/CLAUDE.md). A panic too, not only a fault, since refactor step 64 (4.2).
  Built only; the run is owed (plans/refactor_analysis/sam_board_runs.md).
- **The core clock is chip_atsamd21's `Clocks::Sam::Tree<{.kind = dfllOpenLoop}>` since 2026-10-25** (refactor step
  142 P4, only the `ClockSettings` struct of `src/HWConfig.hpp`): the one register difference is GENDIV0 = 0x100 (DIV
  1) instead of 0x000 - both "not divided" (DS40001882 15.8.4; dominic's Q-5.3-C). resetBody +8 B, `.text` the same
  size (an alignment gap takes it). Readback owed (sam_board_runs.md 142 P4).

## On the bench

- **First run on the board, 2026-12-23** (`EDU`, `just probe=EDU`; DSU.DID 0x10012696 = ATSAMD21G17L; no panel, no load
  cells connected): supply good (battery 3.2 V, 3.3 V rail), sanitize build c2efd18e boots, holds its power after the
  button is let go, `ub` 0. Without a panel: `SSD1680 ... BUSY stuck high` (R29 pulls BUSY up), expected.
- **Flashing needs the button held (or SW1-SW2 bridged) until the flash is done**: a reset releases PA3 (`pwr_hold`,
  R2 pulls it down) and the board switches itself off. After the boot the firmware holds the supply.
- **Fixed 2026-12-23: the AD7124 bring-up failed though the chip is right** ("answers, but is not the chip this
  description is for", every second; `Err adc`). ID 0x06 was read well; ERROR 0x000040 = SPI_IGNORE_ERR made `setup()`
  refuse it, so the log line misleads. Cause: the post filter's internal full-scale calibration takes ~390 ms, the
  driver waited 268 ms (kvasir-libs/drivers.md). Now up at 864 ms, first try, sanitize build b7e164f4, `ub` 0.
- **The four cells at rest** (gain 8, raw codes, 20 s): 507 / 7642 / 1313 / 3195, noise 4-5 counts (~0.2 g); the stored
  factors (~0.043-0.045 g/count) survived the flash.
- **The e-paper works** (2026-12-23, build b7e164f4): number and "g" clean on the glass (dominic looked), 46 refreshes,
  `failures_` 0, `ub` 0; a partial refresh holds BUSY high ~0.33 s. The panel cannot be read back: read `ram_`
  (16 pages x 296 bytes, bit 0 on top) through the printer and draw it to know what the glass should show.
- **Calibrated 2026-12-23 with `tools/calibrate.py`** (`just calibrate cells|platform|runs|feet`; RAM block
  `serviceBlock`, src/Service.hpp): saved factors 0.043151 0.043837 0.045426 0.042719 (`calibration/factors_2026-12-23.json`,
  every reading in `session.jsonl`). They survive power off. **Take the factors from upright loads, not from the cells
  alone upside down**: those fit 0.1 g at 100 g but were up to 11.9 g off at 1 kg on four feet.
- **All four feet must stand** (`just calibrate feet`, none near 0 g) and no cable may pull: a rocking scale moved by up
  to 11 g, and right after a foot was adjusted the zero wandered up to 9 g.
- **Five switch-on runs, 500 g in the middle**: 498.50-498.87 g, empty -0.40 to +0.16 g: it repeats, and was 1.4 g low.
- **How it stands decides the last 0.4 %** (2026-12-23): put down anew (lifted, turned, another spot), 500 g in the middle
  read 499.1-502.4 g by raw codes; left alone it repeats within +-0.35 g over five switch-ons. Right after it is moved the
  zero may creep (up to 6 g in 30 s). So never fit factors to one placement: `just calibrate runs`, one placement per run,
  and a gain of its own per placement in the fit.
- **dominic accepts the remaining error** (2026-12-23); felt pads are already under the load cells, so no feet experiment.
- **The board cannot measure its battery** (schematic): the battery net goes only to the P-FET Q3 and R3/R4, behind Q3 only
  to the boost converter U2 (~SHDN, Vin, L1). The MCU sees 3V3, which stays up until the boost gives out.
- **LED off with OFF** (2026-12-23, build 8d095508, dominic saw it work): `Controller::lit()` goes false when the OFF refresh
  is done (or the panel failed), true again with a click during the shutdown.
- **Battery symbol** (2026-12-23, 2 alkaline AA; divider soldered by dominic, works): C7 upper end (behind Q3) -> 100 k ->
  U1 pin 48 (PB03, AIN11, at the corner: dominic's choice), 100 k and 100 nF to GND at C6's left end; picture
  /home/dominic/scale_battery_wire_pin48.png. `BatteryAdc` (INT1V, gain 1/2, 64 samples) every 125 ms, millivolts in the
  status log line, +-2 mV. An open pin reads a steady 2.75 V (three bars!), so take() first measures with the pull-down:
  0 mV = no divider, no symbol until the next start.
  Calibrated with the DP821A (CH2) and the DMM6500 at the battery connector: raw -15 mV at 3.2 V to -26 mV at 2.2 V
  (Q3's drop), `switchDrop` = 20 mV. The scale ran down to 1.8 V (53 mA). A probe on pin 48 itself pulls the reading
  down by 0.5 % (10 M) and more by hand. With display and load cells
  (50 mA to 69 mA) about 10 mV lower at 2.5 V and 25 at 2.1 V, good enough. dominic saw 3, 2, 1 bars, "battery low" and
  3 bars again on the panel while the supply was stepped. Not tried: a set of real cells run down to the warning.
- **Final check in the kitchen** (2026-12-23, on batteries, the saved `_placements` factors): 500 g read 501 g, 1 kg 1002 g.
  dominic calls the scale finished.
- **Supply current** (2026-12-23, DMM6500 in the + lead, 3.0 V, display and load cells, no debugger, sanitize build):
  on 34.6 mA (LED off 32.7 mA), off 1 nA, i.e. below what the meter resolves. The DP821A's own display reads 9 mA with
  nothing connected: no use for this.
- **Curve**: a square term, `cellCurve` -5e-6 g/g2 per cell (Scale.hpp); the fit over 10 placements gives -4.4e-6 and
  finds the 1 kg weight right. Compared across placements it looked half as strong or absent: that was the gain above.
  Saved factors: `calibration/factors_2026-12-23_placements.json`; those without a curve only fit older firmware. One
  series at 1.5 kg (read 3-4 g high in a placement that was high anyway), nothing above.
- **The button bounced the scale on again** (2026-12-23, dominic saw it): PWR_HOLD went the moment the button was let go,
  the next bounce was a new press; in the log `mode off`, then `mode taring` 0.6-1.4 s later without a new boot. The
  panel's controller lost its supply in that dip and hung (BUSY high, 10 s + 10 s dead). Now: PushButton debounced by
  polling, 3 s shutdown deaf to bounces (a click after 300 ms rest switches on again: worked on the board, `mode off` then `mode taring` 2.2 s later, same boot), panel in deep sleep before the supply goes; panel VCOM 20h (kvasir-libs displays.md), hardware reset in `clean()`.
  A real power-off shows as "boot count starts again" after `mode off`.
- **How the bytes were read** (`adc` is a local of main, so `peek` cannot): find main's return address in the stack
  (the `bl main` + 4 | 1), SP = that address - 12 + the literal at main's `add sp, r6`, plus main's DW_OP_fbreg of
  `adc`, plus gdb's offset of `device_.init_`; `uc_log_client.req_read` in a loop shows the values.
