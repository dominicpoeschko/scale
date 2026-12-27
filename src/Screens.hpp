#pragma once

#include "Filters.hpp"
#include "Fonts.hpp"
#include "Scale.hpp"
#include "View.hpp"
#include "gfx/Color.hpp"
#include "gfx/Config.hpp"
#include "gfx/Text.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

/// What the panel shows, as pure functions of a View: no SDK, no driver, no state. The
/// firmware draws them into the e-paper panel's frame, the host build (host/) into a
/// framebuffer it writes as BMPs.
namespace Scale {

inline constexpr int screenWidth  = 296;
inline constexpr int screenHeight = 128;
inline constexpr int margin       = 10;

/// Text thresholded rather than dithered, and no glyph run cache: the cache is 4.6 KB of
/// .bss out of the target's 16 KB of RAM, and a page redrawn a few times a second has no use
/// for it.
struct ScreenTraits : gfx::MonoCrispTraits {
    static constexpr std::size_t glyphCacheRuns = 0;
};

namespace Detail {
    inline constexpr int readingBox = screenWidth - (2 * margin);

    // The widest readings the clamp lets through, checked against the space they are drawn
    // in: a literal wider than the box is a compile error naming the text and the width.
    inline constexpr int  bigLowest  = -999;   ///< below it the narrow face
    inline constexpr auto widestLow  = Fonts::Big::lit<"-999", readingBox>;
    inline constexpr auto lowest     = Fonts::Narrow::lit<"-9999", readingBox>;
    inline constexpr auto widestHigh = Fonts::Big::lit<"9999", readingBox>;
    static_assert(DisplayReading::lowest == -9999 && DisplayReading::highest == 9999,
                  "the literals above are the clamp's ends");
    inline constexpr auto tare     = Fonts::Word::lit<"TARE", readingBox>;
    inline constexpr auto off      = Fonts::Word::lit<"OFF", readingBox>;
    inline constexpr auto overload = Fonts::Big::lit<"----", readingBox>;
    inline constexpr auto error    = Fonts::Big::lit<"Err", readingBox>;

    /// The battery: its body, the bars in it and the contact at its right end, over the digits.
    inline constexpr int        bars = 3;
    inline constexpr gfx::Rect  battery{screenWidth - margin - 33, 3, 30, 14};
    inline constexpr gfx::Point bar{6, 8};

    inline constexpr std::array<int, 4> calibrationColumns{margin,
                                                           margin + 70,
                                                           margin + 140,
                                                           margin + 210};
    inline constexpr int                calibrationRow = 20;
}   // namespace Detail

namespace Detail {
    /// Every text of a face goes through one of these two, as a Line: a draw call per
    /// literal is an instantiation of the rasteriser per literal, which the debug variant
    /// (-Og, everything inlined into main) does not have the flash for.
    template<typename C>
    [[gnu::noinline]] void small(C&                        c,
                                 gfx::Point                at,
                                 Fonts::Small::Line const& line,
                                 gfx::Anchor               anchor) {
        gfx::Text::draw(c, at, line, gfx::Mono::lit(), anchor);
    }

    template<typename C>
    [[gnu::noinline]] void big(C&                      c,
                               gfx::Point              at,
                               Fonts::Big::Line const& line,
                               gfx::Anchor             anchor) {
        gfx::Text::draw(c, at, line, gfx::Mono::lit(), anchor);
    }

    template<typename C>
    [[gnu::noinline]] void number(C&  c,
                                  int x,
                                  int y,
                                  int value) {
        Fonts::Small::Line line{};
        line.pushInt(value);
        small(c, {x, y}, line, gfx::Anchor::topLeft());
    }

    template<typename Face>
    [[nodiscard]] typename Face::Line lineOf(auto const& literal) {
        typename Face::Line line{};
        line.push(literal);
        return line;
    }
}   // namespace Detail

/// The battery at the top right: three bars, or none and the words. Nothing while it is not known.
template<typename C>
void drawBattery(C&     c,
                 Charge charge) {
    if(charge == Charge::unknown) { return; }
    constexpr auto body = Detail::battery;
    c.fillRect(body, gfx::Mono::lit());
    c.fillRect({body.x + 2, body.y + 2, body.w - 4, body.h - 4}, gfx::Mono::unlit());
    c.fillRect({body.right(), body.y + 4, 3, body.h - 8}, gfx::Mono::lit());
    int const bars = static_cast<int>(charge) - static_cast<int>(Charge::low);
    for(int i = 0; i < bars; ++i) {
        c.fillRect(
          {body.x + 4 + (i * (Detail::bar.x + 2)), body.y + 3, Detail::bar.x, Detail::bar.y},
          gfx::Mono::lit());
    }
    if(charge == Charge::low) {
        Detail::small(c,
                      {body.x - 6, body.y},
                      Detail::lineOf<Fonts::Small>(Fonts::Small::lit<"battery low">),
                      gfx::Anchor::topRight());
    }
}

/// The reading, or ---- for one that is no weight: a cell at its rail, or more than the
/// display has digits for. A scale still on its placeholder factors says so in the corner.
template<typename C>
void drawReading(C&          c,
                 View const& v) {
    gfx::Point const at{screenWidth - margin, screenHeight / 2};
    if(!v.overload && v.reading < Detail::bigLowest) {
        Fonts::Narrow::Line line{};
        line.pushInt(v.reading);
        gfx::Text::draw(c, at, line, gfx::Mono::lit(), gfx::Anchor::right());
    } else {
        Fonts::Big::Line line{};
        if(v.overload) {
            line.push(Detail::overload);
        } else {
            line.pushInt(v.reading);
        }
        Detail::big(c, at, line, gfx::Anchor::right());
    }
    Detail::small(c,
                  {screenWidth - margin, screenHeight - 2},
                  Detail::lineOf<Fonts::Small>(Fonts::Small::lit<"g">),
                  gfx::Anchor::bottomRight());
    if(v.uncalibrated) {
        Detail::small(c,
                      {margin, screenHeight - 2},
                      Detail::lineOf<Fonts::Small>(Fonts::Small::lit<"not calibrated">),
                      gfx::Anchor::bottomLeft());
    }
}

/// Err, and under it which: the ADC does not convert, or the calibration loads gave no
/// factors. A short press leaves it.
template<typename C>
void drawError(C&    c,
               Fault fault) {
    Detail::big(c,
                {screenWidth / 2, screenHeight / 2},
                Detail::lineOf<Fonts::Big>(Detail::error),
                gfx::Anchor::centre());
    Fonts::Small::Line which{};
    switch(fault) {
    case Fault::none:        break;
    case Fault::adc:         which.push(Fonts::Small::lit<"adc">); break;
    case Fault::calibration: which.push(Fonts::Small::lit<"cal">); break;
    }
    Detail::small(c, {screenWidth - margin, screenHeight - 2}, which, gfx::Anchor::bottomRight());
}

/// TARE while the cells settle, OFF. Small and under the digits' place, not in it: large letters
/// there would shine through the next reading.
template<typename C>
void drawWord(C&          c,
              auto const& word) {
    gfx::Text::draw(c,
                    {margin, screenHeight - 2},
                    Detail::lineOf<Fonts::Word>(word),
                    gfx::Mono::lit(),
                    gfx::Anchor::bottomLeft());
}

/// One row per cell -- raw code, its mean, the tara offset, the factor in g per count x 1e6
/// -- with a marker at the corner being calibrated; under it the reading to a tenth of a gram,
/// which corner gets the calibration load next, and whether a press would take it: "wait"
/// until the scale stands still with a load on it, then "ok".
template<typename C>
void drawCalibration(C&          c,
                     View const& v) {
    auto const number = [&c](int x, int y, int value) { Detail::number(c, x, y, value); };
    for(std::size_t i = 0; i < cellCount; ++i) {
        auto const& cell = v.cells[i];
        int const   y    = margin + (static_cast<int>(i) * Detail::calibrationRow);
        if(static_cast<int>(i) == v.calibrationCell) {
            Detail::small(c,
                          {0, y},
                          Detail::lineOf<Fonts::Small>(Fonts::Small::lit<">">),
                          gfx::Anchor::topLeft());
        }
        number(Detail::calibrationColumns[0], y, cell.raw);
        number(Detail::calibrationColumns[1], y, cell.mean);
        number(Detail::calibrationColumns[2], y, cell.offset);
        number(Detail::calibrationColumns[3], y, cell.factorPpm);
    }
    int const          y = margin + (static_cast<int>(cellCount) * Detail::calibrationRow) + 2;
    Fonts::Small::Line total{};
    total.pushFixed(static_cast<float>(v.readingTenths) / 10.0f, 1);
    total.push(Fonts::Small::lit<" g">);
    Detail::small(c, {Detail::calibrationColumns[0], y}, total, gfx::Anchor::topLeft());
    Fonts::Small::Line step{};
    step.push(Fonts::Small::lit<"cell ">);
    step.pushInt(v.calibrationCell + 1);
    step.push(Fonts::Small::lit<" of 4, ">);
    step.pushInt(roundHalfAway(calibrationLoad.numerical_value_in(mp_units::si::gram)));
    step.push(Fonts::Small::lit<" g">);
    Detail::small(c, {screenWidth - margin, y}, step, gfx::Anchor::topRight());
    Fonts::Small::Line status{};
    if(v.calibrationZeroing) {
        status.push(Fonts::Small::lit<"empty the scale: wait">);
    } else if(v.calibrationReady) {
        status.push(Fonts::Small::lit<"press: ok">);
    } else {
        status.push(Fonts::Small::lit<"load the corner: wait">);
    }
    Detail::small(c,
                  {screenWidth - margin, y + Detail::calibrationRow - 2},
                  status,
                  gfx::Anchor::topRight());
}

template<typename C>
void draw(C&          c,
          View const& v) {
    c.clear(gfx::Mono::unlit());
    switch(v.mode) {
    case Mode::taring:
        drawWord(c, Detail::tare);
        drawBattery(c, v.charge);
        break;
    case Mode::weighing:
        drawReading(c, v);
        drawBattery(c, v.charge);
        break;
    case Mode::calibrating: drawCalibration(c, v); break;
    case Mode::off:         drawWord(c, Detail::off); break;
    case Mode::error:       drawError(c, v.fault); break;
    }
}

}   // namespace Scale
