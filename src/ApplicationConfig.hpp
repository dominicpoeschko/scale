#pragma once
#include "HWConfig.hpp"
//

#include "BatteryAdc.hpp"
#include "Controller.hpp"
#include "Scale.hpp"
#include "Screens.hpp"
#include "chip/atsam_common/Sercom_SPIQueued.hpp"
#include "gfx/Display.hpp"
#include "kvasir/Devices/Display/SpiDcsBus.hpp"
#include "kvasir/Devices/Display/Ssd1680.hpp"
#include "kvasir/Devices/GpioLines.hpp"
#include "kvasir/Devices/GpioReset.hpp"
#include "kvasir/Devices/SPI/chips/Ad7124.hpp"
#include "kvasir/Runtime/Standard.hpp"

#include <array>
#include <chip/atsam_common/EIC.hpp>
#include <chip/atsam_common/NVMCTRL.hpp>
#include <chip/atsam_common/SamPushButton.hpp>
#include <chrono>
#include <kvasir/StartUp/StartUp.hpp>

using Clock = HW::SystickClock;
// the fault handler, the stack protector, a boot-loop guard and the boot report (kvasir/Runtime/Standard.hpp)
using Runtime = Kvasir::Runtime::Standard<Clock>;

struct DmacConfig {
    static constexpr auto numberOfChannels = 5;
};

using Dma = Kvasir::DMAC::DmaBase<DmacConfig>;

/// The panel's bus: the queued SERCOM SPI master too, write-only (no MISO pin). The loop runs its
/// handler every turn (its completions are polled there; Epd::turn() runs it too while a transfer
/// is out). Queue depth 2: one device, one frame in flight; an entry is 88 bytes of a 16 KB RAM.
using DisplaySpi = Kvasir::Sercom::SPI::SPIQueued<HW::DisplaySPIConfig,
                                                  Clock,
                                                  Dma,
                                                  Kvasir::DMAC::DMAChannel::ch0,
                                                  Kvasir::DMAC::DMAChannel::ch1,
                                                  Kvasir::DMAC::DMAPriority::p2,
                                                  2>;

/// The ADC's bus: the queued SERCOM SPI master (kvasir_devices SPI/QueueCore.hpp). AnalogSpi::turn()
/// once a loop turn finds its completions and times them out. Queue depth 2, as above.
using AnalogSpi = Kvasir::Sercom::SPI::SPIQueued<HW::AnalogSPIConfig,
                                                 Clock,
                                                 Dma,
                                                 Kvasir::DMAC::DMAChannel::ch2,
                                                 Kvasir::DMAC::DMAChannel::ch3,
                                                 Kvasir::DMAC::DMAPriority::p1,
                                                 2>;

using Uart = Kvasir::Sercom::Usart::UartBehavior<HW::UartConfig,
                                                 Clock,
                                                 Dma,
                                                 Kvasir::DMAC::DMAChannel::ch4,
                                                 Kvasir::DMAC::DMAPriority::p2,
                                                 8>;

struct ButtonConfig {
    static constexpr auto longPressTime = std::chrono::seconds{1};
    // Polled: a level counts once it was read this long without a break. By edges a contact that
    // bounced on release switched a scale on again that had just switched off.
    static constexpr auto debouncePress   = std::chrono::milliseconds{20};
    static constexpr auto debounceRelease = std::chrono::milliseconds{50};
    static constexpr auto useHit          = true;
    static constexpr auto useLong         = true;
    static constexpr auto useLongRelease  = true;
    static constexpr auto useShortRelease = true;
    static constexpr auto useTime         = true;
    static constexpr auto invert          = true;
};

using Button = Kvasir::SamPushButton<Clock, HW::Pin::sw_signal, 4, ButtonConfig>;

using Eic = Kvasir::EIC::EicBase;

using BatteryAdc = HW::BatteryAdc<HW::Pin::battery>;

/// The four load cells as differential channels AIN1/AIN0 .. AIN7/AIN6 on one setup: bipolar,
/// reference and input buffers, gain 8, the post filter at 16.67 SPS, full power, and the
/// bridge excitation switched through PDSW. The same register values the firmware has always
/// written (Ad7124Detail's static_asserts check that).
struct AdcConfig : Kvasir::SPI::Ad7124Defaults {
    static constexpr std::array<Kvasir::SPI::Ad7124Channel, Scale::cellCount> channels{
      {{1, 0}, {3, 2}, {5, 4}, {7, 6}}
    };
    static constexpr Kvasir::SPI::Ad7124Polarity polarity = Kvasir::SPI::Ad7124Polarity::bipolar;
    static constexpr Kvasir::SPI::Ad7124Gain     gain     = Kvasir::SPI::Ad7124Gain::x8;
    static constexpr Kvasir::SPI::Ad7124Buffers  referenceBuffers = Kvasir::SPI::Ad7124Buffers::on;
    static constexpr Kvasir::SPI::Ad7124Buffers  inputBuffers     = Kvasir::SPI::Ad7124Buffers::on;
    static constexpr Kvasir::SPI::Ad7124Filter   filter = Kvasir::SPI::Ad7124Filter::postFilter;
    static constexpr Kvasir::SPI::Ad7124PostFilter postFilter
      = Kvasir::SPI::Ad7124PostFilter::sps16p67;
    static constexpr std::uint16_t                  filterSelect = 1;
    static constexpr Kvasir::SPI::Ad7124Power       power        = Kvasir::SPI::Ad7124Power::full;
    static constexpr Kvasir::SPI::Ad7124PowerSwitch powerSwitch
      = Kvasir::SPI::Ad7124PowerSwitch::closed;

    /// The supplies and the bridges settle after the button switched the scale on.
    static constexpr std::chrono::milliseconds startupDelay{250};
};

using Adc = Kvasir::SPI::Ad7124<AnalogSpi, Clock, HW::Pin::AdcCs, AdcConfig>;

/// What survives power-off: one calibration factor per cell, in grams per ADC count. The
/// default is a placeholder (Scale::DefaultFactors); the first calibration replaces it. The
/// layout is the flash format -- a firmware that changes it reads the stored calibration as
/// invalid.
struct CalibrationData {
    Scale::Factors factors{Scale::defaultFactors};
    auto           operator<=>(CalibrationData const&) const = default;
};

using CalibrationEeprom
  = Kvasir::EepromEmulator<Clock, CalibrationData, 2, Kvasir::Nvm::Array::rwwee>;

/// The 2.9" SSD1680 panel on sercom0, landscape, through gfx: the driver owns the frame,
/// gfx::MonoFrame draws into it, and a frame drawn the same as the last one is not
/// refreshed. Partial refresh; clean() does a full one.
struct EpdConfig : Kvasir::Display::Ssd1680Defaults {
    static constexpr bool partial = true;

    /// -0.8 V, for this panel, an old one (2026-12-23: 00h, 10h .. 44h compared on the glass).
    static constexpr std::uint8_t vcom = 0x20;

    /// Somebody stands in front of it: a panel that hangs is given up after twice what a full
    /// refresh takes, and tried again at once instead of ten seconds later.
    static constexpr std::chrono::milliseconds busyTimeout{6'000};
    static constexpr std::chrono::milliseconds retryAfter{500};
};

/// 4 MHz as the panel has always run here (the SSD1680 takes up to 20 MHz writing, 12.1 Table 12-1).
/// One command slot: the SSD1680 driver hands the bus one transfer at a time (the default 6 are
/// DcsPanel's burst, and more than DisplaySpi's queue depth of 2).
struct EpdBusConfig : Kvasir::Display::SpiDcsBusDefaults {
    static constexpr Kvasir::Units::Hertz writeClock   = Kvasir::Units::hertz(4'000'000);
    static constexpr std::size_t          commandSlots = 1;
};

/// The one display transport: a command with its parameters in one chip-select cycle, D/C flipped
/// between them; the frame's chunks with D/C high.
using EpdBus
  = Kvasir::Display::SpiDcsBus<DisplaySpi, Clock, HW::Pin::DCs, HW::Pin::DisplayDc, EpdBusConfig>;

using Epd = Kvasir::Display::Ssd1680<Clock,
                                     EpdBus,
                                     Kvasir::GpioReset<HW::Pin::DRst>,
                                     Kvasir::GpioBusy<HW::Pin::DBusy>,
                                     EpdConfig>;

/// Epd for gfx::MonoFrame, which draws only when ready(): whenever the page RAM is not being sent,
/// so that a bring-up starts with the picture of now and not with the one before.
struct EpdFrame : Epd {
    [[nodiscard]] static bool ready() { return Epd::drawable(); }
};

static_assert(gfx::MonoPanel<EpdFrame>);
static_assert(Epd::width == Scale::screenWidth && Epd::height == Scale::screenHeight,
              "the screens are laid out for this panel");

using Startup = Kvasir::Startup::Startup<
  HW::ClockSettings,
  Clock,
  HW::ComBackend,
  Runtime,
  Dma,
  // the EIC's clock and enable; Button brings its EXTINT line (pin, sense, filter) and the EIC
  // interrupt
  Eic,
  Button,
  DisplaySpi,
  AnalogSpi,
  BatteryAdc,
  // CalibrationEeprom is not listed either: EepromEmulator has no init step or Isr, it reads its
  // flash row lazily on the first value(), and main() calls its maintain() (the retry) itself.
  Uart,
  HW::PinConfig>;

// The image's safe state (every Hook::SafeState entry of the list) is what each fatal path does first.
template<>
struct Kvasir::Panic::FatalStartReaction<Kvasir::Tag::User> {
    using type = Kvasir::Startup::SafeStateOf<::Startup>;
};
