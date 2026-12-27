#include "ApplicationConfig.hpp"
//

#include "Battery.hpp"
#include "Controller.hpp"
#include "Scale.hpp"
#include "Screens.hpp"
#include "Service.hpp"
#include "Telemetry.hpp"
#include "kvasir/Util/attributes.hpp"
#include "uc_log/uc_log.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <kvasir/StartUp/StartUp.hpp>

using namespace std::chrono_literals;

namespace {
/// How often a screen is drawn when nothing asked for it. Only a picture that differs from
/// the one on the glass is sent and refreshed (Ssd1680::pagesChanged), so this bounds CPU
/// spent drawing, not refreshes.
constexpr auto drawPeriod = 250ms;

constexpr auto statusPeriod = 2s;

/// Eight of these make the battery's reading.
constexpr auto batteryPeriod = 125ms;

/// Lets go of the supply and does nothing but look at the button: running the main loop on while the
/// supply collapses ended in a fault. A press that comes before it has supplies the scale again, and
/// starts it over.
[[noreturn]] void powerDown() {
    // looks in a row, a few hundred thousand a second: some tens of milliseconds
    constexpr std::uint32_t pressed = 20'000;

    apply(clear(HW::Pin::pwr_hold{}), clear(HW::Pin::led{}));
    asm volatile("cpsid i");
    for(std::uint32_t looks = 0; looks < pressed;) {
        bool const up = apply(read(HW::Pin::sw_signal{})) != 0;
        looks         = up ? 0 : looks + 1;
    }
    Kvasir::Chip::reboot();
}

Scale::Controller::Time sinceBoot(Clock::time_point t) {
    return std::chrono::duration_cast<Scale::Controller::Time>(t.time_since_epoch());
}

Scale::ButtonEvent buttonEvent(Button::Event::Type type) {
    using Type = Button::Event::Type;
    switch(type) {
    case Type::hit:          return Scale::ButtonEvent::hit;
    case Type::releaseShort: return Scale::ButtonEvent::releaseShort;
    case Type::longPress:    return Scale::ButtonEvent::longPress;
    case Type::releaseLong:  return Scale::ButtonEvent::releaseLong;
    }
    return Scale::ButtonEvent::hit;
}

/// Found by name in the ELF by tools/calibrate.py, and written by it: `used` keeps the symbol.
[[gnu::used]] constinit Scale::Service::Block serviceBlock{};
}   // namespace

/// The wiring: the ADC, the button and the clock into Scale::Controller, and what it asks
/// for (Scale::Actions) onto the panel, the flash, the supply and the UART. What the scale
/// does is decided in Controller.hpp.
///
/// Sized, whatever the variant: the debug variant's LTO otherwise inlines the log printer
/// and the drivers' state machines into every place main() uses them, and which of them it
/// picks swings its size by tens of kilobytes from one added log line to the next -- past
/// the 128 KB of flash, as measured. The release variants are sized anyway.
[[KVASIR_MINSIZE]] int main() {
    // the boot line (version, reset cause, what the run before ended in) came from Boot::Report before main

    Adc               adc{};
    Scale::Controller scale{CalibrationEeprom::value().factors, sinceBoot(Clock::now())};
    gfx::MonoFrame<EpdFrame, Scale::ScreenTraits> screen{};
    std::array<char, Scale::maxCsvLine>           csv{};

    if(!scale.calibrated()) { UC_LOG_W("no calibration in flash: placeholder factors"); }

    auto           nextDraw    = Clock::now();
    auto           nextStatus  = nextDraw + statusPeriod;
    auto           lastMode    = scale.mode();
    auto           nextBattery = nextDraw;
    Scale::Battery battery{};
    bool cleanNext = false;   // a full refresh, with the screen of now: after the next one drawn

    auto const carryOut = [&] [[KVASIR_MINSIZE]] (Scale::Actions const& a, Clock::time_point now) {
        if(a.holdPower) { apply(set(HW::Pin::pwr_hold{})); }
        if(a.sleepPanel) { Epd::sleep(); }
        if(a.releasePower) { powerDown(); }
        if(a.clean) { cleanNext = true; }
        if(a.redraw) { nextDraw = now; }
        if(a.save) {
            auto const& f = scale.factors();
            UC_LOG_I("calibrated: factors {} {} {} {}", f[0], f[1], f[2], f[3]);
            CalibrationEeprom::value().factors = f;
            CalibrationEeprom::writeValue();
        }
    };

    while(true) {
        auto const now = Clock::now();

        AnalogSpi::turn();
        DisplaySpi::turn();
        adc.turn();
        bool round = false;
        if(auto const conversion = adc.nextConversion()) {
            auto const a = scale.conversion(conversion->channel, conversion->code, sinceBoot(now));
            carryOut(a, now);
            round = a.round;
            if(a.round && Uart::operationState() == Uart::OperationState::succeeded) {
                auto const ns
                  = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch());
                auto const n = Scale::csvLine(csv, ns.count(), scale.cells().raws(), adc.missed());
                Uart::sendNocopy(csv.data(), csv.data() + n);
            }
        }

        Button::handler([&](auto event, auto const& at) {
            carryOut(scale.button(buttonEvent(event), sinceBoot(at)), now);
        });

        carryOut(
          scale.tick(sinceBoot(now),
                     {.idle = Epd::ready(), .failed = Epd::failed(), .asleep = Epd::asleep()}),
          now);
        if(scale.lit()) {
            apply(set(HW::Pin::led{}));
        } else {
            apply(clear(HW::Pin::led{}));
        }

        if(auto const millivolts = BatteryAdc::take()) { battery.push(*millivolts); }
        if(now >= nextBattery) {
            nextBattery = now + batteryPeriod;
            BatteryAdc::start();
        }

        carryOut(Scale::Service::serve(serviceBlock, scale, sinceBoot(now)), now);
        Scale::Service::publish(serviceBlock, scale, sinceBoot(now), round);

        if(now >= nextDraw && Epd::drawable()) {
            nextDraw    = now + drawPeriod;
            auto view   = scale.view();
            view.charge = battery.charge();
            if(screen.frame([&](auto& c) { Scale::draw(c, view); })
               && view.mode == Scale::Mode::off)
            {
                scale.offShown();
            }
            if(cleanNext) {
                cleanNext = false;
                Epd::clean();
            }
        }

        if(scale.mode() != lastMode) {
            lastMode = scale.mode();
            UC_LOG_I("mode {} fault {}", lastMode, scale.fault());
        }

        if(now > nextStatus) {
            nextStatus += statusPeriod;
            UC_LOG_D("reading {} g mode {} adc answering {} conversions {} missed {} battery {} mV",
                     scale.shown(),
                     scale.mode(),
                     adc.answering(),
                     adc.conversions(),
                     adc.missed(),
                     battery.millivolts());
        }

        Epd::turn();
        // a write the NVM controller refused, retried from here: this loop calls its drivers' handlers itself and never
        // runs Startup::run<Kvasir::Hook::MainLoop>(), which is where a listed store's maintain() would run
        CalibrationEeprom::turn();
        Runtime::StackProtector::turn();
        Runtime::Guard::turn();   // the boot guard: a run this long is healthy
    }
}

template struct Kvasir::Startup::Start<Startup>;
