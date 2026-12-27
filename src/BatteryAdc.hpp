#pragma once

#include "chip/NvmCalibration_Traits.hpp"
#include "chip/PM.hpp"
#include "kvasir/Io/PinFactories.hpp"
#include "kvasir/Register/Register.hpp"
#include "peripherals/ADC.hpp"
#include "peripherals/PORT.hpp"

#include <cstdint>
#include <optional>
#include <type_traits>

/// The battery voltage through the SAM D21's own ADC: PB03 is AIN11 (DS40001882L Table 7-2, the L variant), behind a
/// divider by two (100 k / 100 k, 100 nF) at the switched battery. One measurement is 64 conversions, in the
/// background; nothing here waits for one.
namespace HW {

template<typename Pin>
struct BatteryAdc {
    using Regs = Kvasir::Peripheral::ADC::Registers<>;
    using Port = Kvasir::Peripheral::PORT::Registers<>;
    static_assert(std::is_same_v<Pin,
                                 Kvasir::Io::PinLocation<1,
                                                         3>>,
                  "AIN11 is PB03");

    static constexpr auto powerClockEnable
      = list(typename Kvasir::PM::Enable<Regs::baseAddr>::action{});

    // Pulled down at first, for the check of the divider (take()); analog afterwards.
    static constexpr auto initStepPinConfig
      = list(action(Kvasir::Io::Action::Input<Kvasir::Io::PullConfiguration::pullDown>{}, Pin{}));

    /// Everything but the start. The factory's BIAS and LINEARITY "must be loaded" by software (33.5.10).
    static void runtimeInit() {
        using Kvasir::Register::value;
        auto const cal = Kvasir::Nvm::calibration();
        apply(Regs::CALIB::overrideDefaults(write(Regs::CALIB::linearity_cal, cal.adcLinearity),
                                            write(Regs::CALIB::bias_cal, cal.adcBiasCal)));
        // INT1V: 0.98 V to 1.02 V (Table 37-38), whatever VDDANA does
        apply(Regs::REFCTRL::overrideDefaults(write(Regs::REFCTRL::REFSELValC::int1v),
                                              set(Regs::REFCTRL::refcomp)));
        // 64 samples averaged to 12 bits: ADJRES 4, RESSEL 16BIT (Table 33-3)
        apply(
          Regs::AVGCTRL::overrideDefaults(write(Regs::AVGCTRL::SAMPLENUMValC::_64),
                                          write(Regs::AVGCTRL::adjres, value<std::uint8_t, 4>())));
        apply(Regs::SAMPCTRL::overrideDefaults(
          write(Regs::SAMPCTRL::samplen, value<std::uint8_t, 63>())));
        // GCLK_ADC 48 MHz / 64 = 750 kHz: 30 kHz to 2100 kHz (Table 37-24)
        apply(Regs::CTRLB::overrideDefaults(write(Regs::CTRLB::RESSELValC::_16bit),
                                            write(Regs::CTRLB::PRESCALERValC::div64)));
        // gain 1/2: 0 V to 2 V at the pin
        apply(Regs::INPUTCTRL::overrideDefaults(write(Regs::INPUTCTRL::MUXPOSValC::pin11),
                                                write(Regs::INPUTCTRL::MUXNEGValC::gnd),
                                                write(Regs::INPUTCTRL::GAINValC::div2)));
        apply(Regs::CTRLA::overrideDefaults(set(Regs::CTRLA::enable)));
    }

    static void start() { apply(Regs::SWTRIG::overrideDefaults(set(Regs::SWTRIG::start))); }

    /// The battery in millivolts, once per start(); 0 on a board without the divider.
    ///
    /// Its open pin reads a steady 2.75 V, as good as cells (measured on PB09, 2026-12-23), but 0 with the pull-down.
    /// The divider's 50 k hold their own against the pull-down's 20 k to 60 k: at least 0.28 of the voltage.
    /// The pull-down works only while the pin is not on its analog function; the ADC reads it all the same.
    [[nodiscard]] static std::optional<int> take() {
        if(!apply(read(Regs::INTFLAG::resrdy))) { return std::nullopt; }
        auto const code = static_cast<int>(apply(read(Regs::RESULT::result)));   // clears RESRDY
        auto const millivolts = code * fullScale / 4096;
        switch(step_) {
        case Step::first:   // not to be used after a change of the reference (33.6.2.1)
            step_ = Step::pulledDown;
            return std::nullopt;
        case Step::pulledDown:
            if(millivolts < leastPulledDown) {
                step_ = Step::open;
                return 0;
            }
            // function B, analog (Table 7-2), without the input buffer
            apply(action(Kvasir::Io::Action::PinFunction<1>{}, Pin{}));
            apply(clear(Port::template PINCFG1<3>::inen));
            step_ = Step::measuring;
            return std::nullopt;
        case Step::open:      return 0;
        case Step::measuring: break;
        }
        return millivolts + switchDrop;
    }

private:
    /// 1.0 V, twice that by the gain, twice again by the divider.
    static constexpr int fullScale = 4'000;

    /// The cells against C7: the power switch Q3 drops the more the lower they are, and the reference is a little
    /// off. Against a DMM6500 at the battery connector (2026-12-23, without display and load cells, 34 mA to 53 mA)
    /// the readings were low by 15 mV at 3.2 V, 18 at 2.6 V, 26 at 2.2 V, 35 at 2.0 V and 75 at 1.8 V.
    static constexpr int switchDrop = 20;

    /// Cells at 1.6 V, empty, still give 450 with the pull-down.
    static constexpr int leastPulledDown = 200;

    enum class Step : std::uint8_t { first, pulledDown, open, measuring };
    static inline constinit Step step_{Step::first};
};

}   // namespace HW
