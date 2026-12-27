#pragma once

// uc_log.hpp reads kvasir_config.hpp (log sink, log clock) before anything else; every other header in
// any order.
#include "chip/atsam_common/Sercom_SPI.hpp"
#include "chip/chip.hpp"
#include "kvasir/Port/Extends.hpp"
#include "uc_log/uc_log.hpp"

#include <chip/atsam_common/Sercom_Usart.hpp>

namespace HW {
using ComBackend = uc_log::ComBackend<uc_log::Tag::User>;

namespace Pin {
    using sw_signal = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin2));
    using pwr_hold  = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin3));

    // The SSD1680 e-paper panel, sercom0.
    using DBusy      = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin5));
    using DRst       = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin6));
    using DisplayDc  = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin7));
    using DSclk      = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin9));
    using DCs        = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin10));
    using DisplaySdi = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin11));

    // The AD7124 load cell ADC, sercom1.
    using ADout = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin16));
    using AdcCs = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin17));
    using ADin  = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin18));
    using ASclk = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin19));

    /// Half the switched battery: 100 k / 100 k and 100 nF, added by hand (README.md).
    using battery = decltype(makePinLocation(Kvasir::Io::portB, Kvasir::Io::pin3));

    using led = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin21));

    // The CSV stream of raw codes, sercom3, transmit only.
    using tx = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin22));
    using rx = decltype(makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin23));
}   // namespace Pin

struct ClockSettings {
    // 48 MHz from the DFLL in open loop (chip/DFLL.hpp: the coarse value the factory measured for
    // this die, fine at mid-scale), through chip_atsamd21's Tree (chip/ClockTree.hpp): generator 0
    // undivided (GENDIV.DIV 1 - 0 and 1 with DIVSEL 0 are both "not divided", SAM D21 DS40001882
    // 15.8.4 GENCTRL.DIVSEL), the flash wait states for 48 MHz at 2.7 V to 3.63 V (SAM D21 Table
    // 37-42, chip/ClockLimits.hpp): 1.
    using Tree = Kvasir::Clocks::Sam::Tree<{.cpu  = clockSpeedValue,
                                            .kind = Kvasir::Clocks::Sam::Source::dfllOpenLoop}>;
    static_assert(Tree::waitStates == 1,
                  "the expected wait states");

    // What peripheryClockInit routes, as Startup resources (atsam_common Clocks.hpp): generator 0
    // to SERCOM0/1/3. Each driver claims its core clock at the clockSpeed its config says; the main
    // clock and the processor clock SysTick counts come from the Tree.
    using Provides = brigand::append<
      Tree::Provides,
      brigand::list<Kvasir::Hal::Clk<Kvasir::Clocks::ClkSercomCore<0>, clockSpeedValue>,
                    Kvasir::Hal::Clk<Kvasir::Clocks::ClkSercomCore<1>, clockSpeedValue>,
                    Kvasir::Hal::Clk<Kvasir::Clocks::ClkSercomCore<3>, clockSpeedValue>>>;

    static void coreClockInit() { Tree::coreClockInit(); }

    static void peripheryClockInit() {
        using Kvasir::Register::value;
        using namespace Kvasir::GCLK;
        apply(PeripheralChannelController<0, Peripheral::sercom0_core>::enable(),
              PeripheralChannelController<0, Peripheral::sercom1_core>::enable(),
              PeripheralChannelController<0, Peripheral::sercom3_core>::enable(),
              PeripheralChannelController<0, Peripheral::adc>::enable(),
              GenericClockGenerator<2, GeneratorSource::osculp32k, 0>::enable(),
              PeripheralChannelController<2, Peripheral::wdt>::enable(),
              PeripheralChannelController<2, Peripheral::eic>::enable(),
              PeripheralChannelController<2, Peripheral::evsys_0>::enable());
    }
};

struct DisplaySPIConfig {
    static constexpr auto clockSpeed = clockSpeedValue;

    static constexpr auto instance        = 0;
    static constexpr auto misoPinLocation = Kvasir::Io::NotUsed<>{};
    static constexpr auto mosiPinLocation = Pin::DisplaySdi{};
    static constexpr auto sclkPinLocation = Pin::DSclk{};
    // Chip select is a GPIO the queued master drives per transfer (Display::SpiDcsBus).
    static constexpr auto csPinLocation = Kvasir::Io::NotUsed<>{};
    static constexpr auto baudRate      = 4'000'000;
    static constexpr auto mode          = Kvasir::Hal::ClockMode::mode0;
    static constexpr auto isrPriority   = 1;
};

struct AnalogSPIConfig {
    static constexpr auto clockSpeed = clockSpeedValue;

    static constexpr auto instance        = 1;
    static constexpr auto misoPinLocation = Pin::ADout{};
    static constexpr auto mosiPinLocation = Pin::ADin{};
    static constexpr auto sclkPinLocation = Pin::ASclk{};
    // Chip select is a GPIO the queued master drives per frame (the Ad7124's Lines).
    static constexpr auto csPinLocation = Kvasir::Io::NotUsed<>{};
    static constexpr auto baudRate      = 8'000'000;
    static constexpr auto mode          = Kvasir::Hal::ClockMode::mode3;
    static constexpr auto isrPriority   = 1;
};

struct UartConfig {
    static constexpr auto clockSpeed = clockSpeedValue;

    static constexpr auto instance      = 3;
    static constexpr auto rxPinLocation = Kvasir::Io::NotUsed<>{};
    static constexpr auto txPinLocation = Pin::tx{};
    static constexpr auto baudRate      = 921'600;
    static constexpr auto dataBits      = Kvasir::Hal::Uart::DataBits::bits8;
    static constexpr auto parity        = Kvasir::Hal::Uart::Parity::none;
    static constexpr auto stopBits      = Kvasir::Hal::Uart::StopBits::stop1;
    static constexpr auto isrPriority   = 3;
};

struct PinConfig {
    static constexpr auto initStepPinConfig = list(
      // Latch the supply on as early as possible: the button only starts the regulator, and
      // clearing pwr_hold is how the scale switches itself off. Every high level is given by
      // makeOutputInitHigh: a set() of the pin in this list would run before makeOutput's OUTCLR
      // (one step goes out highest address first) and leave it low.
      makeOutputInitHigh(Pin::pwr_hold{}),
      makeOutputInitHigh(Pin::led{}),
      // ADC and panel chip selects, idle high.
      makeOutputInitHigh(Pin::AdcCs{}),
      makeOutputInitHigh(Pin::DCs{}),
      // The panel's control lines (kvasir_devices: Kvasir::GpioReset, SpiDcsBus's D/C, GpioBusy). RST
      // starts low, holding the controller in reset until its driver releases it.
      makeOutput(Pin::DRst{}),
      makeOutput(Pin::DisplayDc{}),
      makeInput(Pin::DBusy{}));

    // The safe state (Hook::SafeState), on every fatal path (the image's fatal start): the power hold released.
    static void safeState() { apply(clear(Pin::pwr_hold{})); }

    using Extends = Kvasir::Startup::Extend<Kvasir::Hook::SafeState, &safeState>;
};

}   // namespace HW
