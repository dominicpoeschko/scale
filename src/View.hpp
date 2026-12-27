#pragma once

#include "Battery.hpp"
#include "Scale.hpp"

#include <array>
#include <cstdint>

/// What the scale is doing and what a screen shows of it, free of gfx and of the SDK:
/// Controller.hpp fills a View, Screens.hpp draws one.
namespace Scale {

enum class Mode : std::uint8_t {
    taring,        ///< settling after power-up or a short press; the offsets are taken at the end
    weighing,      ///< the reading
    calibrating,   ///< the per-cell table, one corner per short press
    off,           ///< OFF, shown while the button is held and kept on the glass without power
    error,         ///< Err and a Fault, until a short press or the fault going away
};

enum class Fault : std::uint8_t {
    none,
    adc,           ///< no round of conversions for Controller::AdcTimeout
    calibration,   ///< the four corner loads do not give a usable set of factors
};

/// Everything a screen shows.
struct View {
    struct Cell {
        int raw{};
        int mean{};
        int offset{};
        int factorPpm{};   ///< the calibration factor x 1e6
    };

    Mode   mode{Mode::taring};
    Fault  fault{Fault::none};
    int    reading{};        ///< whole grams, as shown
    bool   overload{};       ///< a cell at its rail or the reading past the display
    bool   uncalibrated{};   ///< weighing with the placeholder factors
    Charge charge{Charge::unknown};
    std::array<Cell, cellCount> cells{};
    int                         readingTenths{};   ///< tenths of a gram, for calibration
    int                         calibrationCell{};
    bool                        calibrationZeroing{};   ///< waiting for the empty scale to settle
    bool                        calibrationReady{};     ///< settled with a load: a press captures
};

}   // namespace Scale
