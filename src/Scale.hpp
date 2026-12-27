#pragma once

#include "Filters.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <kvasir/Util/SelfTest.hpp>
#include <limits>
#include <mp-units/systems/si.h>
#include <optional>
#include <span>
#include <utility>

/// The weighing itself, free of the SDK: raw ADC codes in, a mass out. main() feeds it from
/// the AD7124, the host build and the static_asserts below from made-up codes.
namespace Scale {

/// What a reading is: a mass in grams, as a float. The unit is in the type up to where a
/// number is drawn or logged.
///
/// This is a kitchen scale for loads up to 5..10 kg, and everything the firmware shows was
/// sized for grams: four digits up to 9999 is 10 kg, the display holds still inside half a
/// gram, and the calibration page shows the reading to a tenth of a gram.
using Mass = mp_units::quantity<mp_units::si::gram, float>;

inline constexpr std::size_t cellCount = 4;

/// The load put over one corner after the other while calibrating. It wants to be a fair
/// part of the range: the factors come out only as exact as this load stands out of the
/// noise, and 60 g -- what the firmware used to ask for -- is a hundredth of the range.
inline constexpr Mass calibrationLoad = 500.0f * mp_units::si::gram;

/// The range a reading is shown in, in grams, and how far past a rounding boundary it must
/// be before the display moves. The big face has room for four characters, a slightly smaller one
/// for the fifth of -1000 and below; Screens.hpp checks both against the layout at compile time.
inline constexpr float readingMin        = -9999.0f;
inline constexpr float readingMax        = 9999.0f;
inline constexpr float readingHysteresis = 0.2f;

using DisplayReading = StableReading<readingMin, readingMax, readingHysteresis>;

/// Rounds (one conversion of every cell; about four a second with the 16.67 SPS post
/// filter) a cell's mean code is taken over. Tara and calibration read the means, so both
/// wait for this many quiet rounds.
inline constexpr std::size_t meanRounds = 16;

/// The reading's filter (AdaptiveFilter), in grams. From the AD7124's data sheet noise a
/// round's sum of four cells should have about 0.3 g rms, so 2 g is a step and not noise, and
/// within 1.5 g is still. That is an estimate, not a measurement of this board: check it
/// against a recorded CSV with host/replay_csv. Noise above ~0.5 g rms would keep the scale
/// from ever counting as settled, and tara would run into Controller::TaraTimeout.
inline constexpr float filterAlpha = 0.125f;
inline constexpr float filterStep  = 2.0f;
inline constexpr float filterQuiet = 1.5f;

/// Quiet rounds that make the reading stable: a second.
inline constexpr std::uint16_t stableRounds = 4;

/// Zero tracking: an empty scale that has been stable for `ZeroTrackRounds` and reads less
/// than `ZeroTrackBand` has its zero moved towards what it reads, by no more than
/// `ZeroTrackStep` grams a round (half a gram a second): drift with temperature goes, a load
/// stays.
inline constexpr float         zeroTrackBand   = 1.0f;
inline constexpr float         zeroTrackStep   = 0.125f;
inline constexpr std::uint16_t zeroTrackRounds = 8;

/// A bipolar code this close to either end of the 24 bits is a cell at its rail -- overload,
/// or a broken wire -- and not a weight.
inline constexpr std::int32_t railCode = 8'300'000;

/// The least a calibration load must move the most loaded cell, in counts, to be taken for
/// a load at all.
inline constexpr float minCalibrationSpan = 200.0f;

/// Grams per ADC count, per cell. Also the flash format of the calibration.
///
/// The measurement is ratiometric (the cells' excitation is the ADC's reference), so a
/// code is 2^23 x gain 8 x S x m / FS: with kitchen cells of 2.5..5 kg at 1..2 mV/V a
/// factor comes out around 0.02..0.07 g per count. A cell wired the other way round has a
/// negative one.
using Factors = std::array<float, cellCount>;

/// What the firmware starts with before its first calibration: a placeholder, well below
/// what a real cell gives. A scale that still has it says so on the screen.
inline constexpr Factors defaultFactors{0.0027f, 0.0027f, 0.0027f, 0.0027f};

inline constexpr float factorMin = 0.0001f;
inline constexpr float factorMax = 1.0f;

/// The cells give a little more per gram the more they carry: grams per square gram on one cell. From
/// 32 loads of 200 g to 1 kg on this scale (calibration/): with straight cells 500 g in the middle read
/// 1.4 g low while 1 kg over a corner read right.
inline constexpr float cellCurve = -5.0e-6f;
/// The most one cell carried in that measurement, about. Past it the correction stays what it is here.
inline constexpr float curveLimit = 1'000.0f;

/// What a cell carries, from what it reads with its factor alone.
[[nodiscard]] constexpr float straightened(float grams,
                                           float curve) {
    auto const g = std::clamp(grams, -curveLimit, curveLimit);
    return grams + curve * g * (g < 0.0f ? -g : g);
}

static_assert(straightened(0.0f,
                           cellCurve)
                == 0.0f
              && straightened(-100.0f,
                              -1e-4f)
                   == -99.0f
              && straightened(100.0f,
                              -1e-4f)
                   == 99.0f);
static_assert(straightened(3'000.0f,
                           -1e-5f)
                == 2'990.0f,
              "past the limit the correction stays");

/// Factors a scale can have: finite and of a believable size. What flash holds is checked
/// with this before it is used, and what a calibration computes before it is stored.
[[nodiscard]] constexpr bool plausible(Factors const& factors) {
    return std::ranges::all_of(factors, [](float f) {
        auto const a = f < 0.0f ? -f : f;
        return a >= factorMin && a <= factorMax;   // false for NaN
    });
}

static_assert(plausible(defaultFactors)
              && plausible({0.05f,
                            -0.05f,
                            0.02f,
                            0.07f}));
static_assert(!plausible({0.05f,
                          0.0f,
                          0.05f,
                          0.05f})
              && !plausible({0.05f,
                             60.0f,
                             0.05f,
                             0.05f}));
static_assert(!plausible({0.05f,
                          0.05f,
                          std::numeric_limits<float>::quiet_NaN(),
                          0.05f})
              && !plausible({std::numeric_limits<float>::infinity(),
                             0.05f,
                             0.05f,
                             0.05f}));

/// What one calibration load does to the four cells: mean code less tara offset, per cell.
using CornerRow = std::array<float, cellCount>;

/// The factors from four loads, one over each corner; `loads` in grams, of straight cells.
///
/// A load over a corner does not sit on that corner's cell alone -- the platform spreads it
/// over all four -- so a cell's factor cannot be had from its own code. But each placement
/// says sum_j factor_j x row_j = load, and four placements that differ are four equations
/// for the four factors: solved here by elimination with partial pivoting. Nothing when the
/// placements do not differ enough to tell the cells apart (the load in the middle every
/// time, a press without moving it).
[[nodiscard]] constexpr std::optional<Factors> solveStraight(std::array<CornerRow,
                                                                        cellCount> const& rows,
                                                             std::array<float,
                                                                        cellCount> const& loads) {
    constexpr auto n         = cellCount;
    constexpr auto magnitude = [](float v) { return v < 0.0f ? -v : v; };

    std::array<std::array<float, n + 1>, n> m{};
    float                                   largest = 0.0f;
    for(std::size_t i = 0; i < n; ++i) {
        for(std::size_t j = 0; j < n; ++j) {
            m[i][j] = rows[i][j];
            largest = std::max(largest, magnitude(rows[i][j]));
        }
        m[i][n] = loads[i];
    }
    // A pivot this small against the loads themselves is two placements saying the same.
    auto const least = largest * 0.05f;
    if(!(least > 0.0f)) { return std::nullopt; }

    for(std::size_t col = 0; col < n; ++col) {
        std::size_t pivot = col;
        for(std::size_t r = col + 1; r < n; ++r) {
            if(magnitude(m[r][col]) > magnitude(m[pivot][col])) { pivot = r; }
        }
        if(!(magnitude(m[pivot][col]) >= least)) { return std::nullopt; }
        std::swap(m[col], m[pivot]);
        for(std::size_t r = col + 1; r < n; ++r) {
            auto const k = m[r][col] / m[col][col];
            for(std::size_t c = col; c <= n; ++c) { m[r][c] -= k * m[col][c]; }
        }
    }
    Factors f{};
    for(std::size_t i = n; i-- > 0;) {
        float v = m[i][n];
        for(std::size_t j = i + 1; j < n; ++j) { v -= m[i][j] * f[j]; }
        f[i] = v / m[i][i];
    }
    return f;
}

/// The factors from four loads of `load` grams, one over each corner, of cells with that `curve`: what
/// the curve takes from each load depends on the factors, so they are solved again with it a few times.
[[nodiscard]] constexpr std::optional<Factors> solveCorners(std::array<CornerRow,
                                                                       cellCount> const& rows,
                                                            float                        load,
                                                            float curve = cellCurve) {
    std::array<float, cellCount> loads{};
    loads.fill(load);
    auto f = solveStraight(rows, loads);
    for(int again = 0; f && plausible(*f) && again < 3; ++again) {
        for(std::size_t i = 0; i < cellCount; ++i) {
            loads[i] = load;
            for(std::size_t j = 0; j < cellCount; ++j) {
                auto const g = rows[i][j] * (*f)[j];
                loads[i] += g - straightened(g, curve);
            }
        }
        f = solveStraight(rows, loads);
    }
    return f;
}

/// Four load cells to one mass: per cell a moving mean of its codes, a tara offset and a
/// calibration factor; the mass is the sum over the cells of (code - offset) x factor,
/// straightened, through an AdaptiveFilter.
class LoadCells {
public:
    constexpr explicit LoadCells(Factors const& factors,
                                 float          curve = cellCurve)
      : factors_{factors}
      , curve_{curve} {}

    /// A conversion of cell `cell`. The cells convert in order; the last one completes a
    /// round, which updates the mass and returns true.
    constexpr bool add(std::size_t  cell,
                       std::int32_t code) {
        if(cell >= cellCount) { return false; }
        raw_[cell] = code;
        means_[cell].push(code);
        if(cell + 1 != cellCount) { return false; }
        grams_.push(gramsNow_());
        trackZero_();
        return true;
    }

    /// Forget the means: what tara() takes is then measured from here on, not before.
    constexpr void startTara() {
        for(auto& m : means_) { m.reset(); }
    }

    /// Every mean is over a full window.
    [[nodiscard]] constexpr bool taraReady() const {
        return std::ranges::all_of(means_, [](auto const& m) { return m.full(); });
    }

    /// Take the current means as zero. The reading is then zero by definition -- not what
    /// the last round's noise happens to make of it.
    constexpr void tara() {
        for(std::size_t i = 0; i < cellCount; ++i) { offsets_[i] = mean(i); }
        grams_.reset(0.0f);
        zeroRounds_ = 0;
    }

    constexpr void setZeroTracking(bool on) {
        zeroTracking_ = on;
        zeroRounds_   = 0;
    }

    /// New factors, and the reading restarted in their grams.
    constexpr void setFactors(Factors const& factors) {
        factors_ = factors;
        grams_.reset(gramsNow_());
    }

    /// What a calibration load over one corner does to the four cells, for solveCorners().
    /// Nothing when no cell moved by MinCalibrationSpan: there is no load.
    [[nodiscard]] constexpr std::optional<CornerRow> cornerRow() const {
        CornerRow row{};
        float     most = 0.0f;
        for(std::size_t i = 0; i < cellCount; ++i) {
            row[i] = mean(i) - offsets_[i];
            most   = std::max(most, row[i] < 0.0f ? -row[i] : row[i]);
        }
        if(!(most >= minCalibrationSpan)) { return std::nullopt; }
        return row;
    }

    [[nodiscard]] constexpr Mass reading() const { return grams_.value() * mp_units::si::gram; }

    /// The reading has been quiet for a second.
    [[nodiscard]] constexpr bool stable() const { return grams_.quietRounds() >= stableRounds; }

    /// Quiet for as long as the means look back, and the means full: they hold nothing but
    /// the scale as it stands now.
    [[nodiscard]] constexpr bool settled() const {
        return taraReady() && grams_.quietRounds() >= meanRounds;
    }

    /// A cell is at its rail.
    [[nodiscard]] constexpr bool overloaded() const {
        return std::ranges::any_of(raw_,
                                   [](std::int32_t c) { return c >= railCode || c <= -railCode; });
    }

    [[nodiscard]] constexpr std::int32_t raw(std::size_t cell) const { return raw_[cell]; }

    [[nodiscard]] constexpr std::span<std::int32_t const,
                                      cellCount>
    raws() const {
        return raw_;
    }

    /// Counts, not a mass: the mean code of one cell.
    [[nodiscard]] constexpr float mean(std::size_t cell) const {
        return means_[cell].average<float>().value_or(0.0f);
    }

    [[nodiscard]] constexpr float offset(std::size_t cell) const { return offsets_[cell]; }

    [[nodiscard]] constexpr float factor(std::size_t cell) const { return factors_[cell]; }

    [[nodiscard]] constexpr Factors const& factors() const { return factors_; }

private:
    [[nodiscard]] constexpr float gramsNow_() const {
        float g = 0.0f;
        for(std::size_t i = 0; i < cellCount; ++i) {
            g += straightened((static_cast<float>(raw_[i]) - offsets_[i]) * factors_[i], curve_);
        }
        return g;
    }

    constexpr void trackZero_() {
        auto const g     = grams_.value();
        bool const empty = zeroTracking_ && stable() && g > -zeroTrackBand && g < zeroTrackBand;
        if(!empty) {
            zeroRounds_ = 0;
            return;
        }
        if(zeroRounds_ < zeroTrackRounds) {
            ++zeroRounds_;
            return;
        }
        float total = 0.0f;
        for(std::size_t i = 0; i < cellCount; ++i) {
            total += (mean(i) - offsets_[i]) * factors_[i];
        }
        auto const size = total < 0.0f ? -total : total;
        if(!(size > 0.0f)) { return; }
        auto const k = size > zeroTrackStep ? zeroTrackStep / size : 1.0f;
        for(std::size_t i = 0; i < cellCount; ++i) { offsets_[i] += k * (mean(i) - offsets_[i]); }
        grams_.shift(-k * total);
    }

    using Filter = AdaptiveFilter<filterAlpha, filterStep, filterQuiet>;

    std::array<std::int32_t, cellCount>                            raw_{};
    std::array<MovingAverage<std::int32_t, meanRounds>, cellCount> means_{};
    std::array<float, cellCount>                                   offsets_{};
    Factors                                                        factors_{};
    float                                                          curve_{};
    Filter                                                         grams_{};
    std::uint16_t                                                  zeroRounds_{};
    bool                                                           zeroTracking_{};
};

// The tests below run in one variant only (SELFTEST_VARIANT, kvasir/Util/SelfTest.hpp): they are much of the
// compile time.
#if KVASIR_SELFTEST
namespace Detail {
    /// `rounds` rounds of the same four codes.
    constexpr void feed(LoadCells&                   cells,
                        std::array<std::int32_t,
                                   cellCount> const& codes,
                        int                          rounds) {
        for(int r = 0; r < rounds; ++r) {
            for(std::size_t c = 0; c < cellCount; ++c) { cells.add(c, codes[c]); }
        }
    }

    [[nodiscard]] constexpr bool near(float a,
                                      float b,
                                      float tolerance) {
        auto const d = a - b;
        return d <= tolerance && d >= -tolerance;
    }
}   // namespace Detail

static_assert(
  [] {
      LoadCells cells{
        {1.0f, 1.0f, 1.0f, 1.0f},
        0.0f
      };
      Detail::feed(cells, {100, 100, 100, 100}, 16);
      cells.tara();
      auto const zero = cells.reading() == 0.0f * mp_units::si::gram;
      Detail::feed(cells, {160, 100, 100, 100}, 2);   // a step: shown after two rounds
      return zero && cells.reading() == 60.0f * mp_units::si::gram;
  }(),
  "tara zeroes the reading, a load shows after two rounds");
static_assert(
  [] {
      LoadCells cells{
        {1.0f, 1.0f, 1.0f, 1.0f}
      };
      Detail::feed(cells, {100, 100, 100, 100}, 15);
      Detail::feed(cells, {101, 100, 100, 100}, 1);   // the last round before tara is noisy
      cells.tara();
      return cells.reading() == 0.0f * mp_units::si::gram;
  }(),
  "after tara the reading is zero, whatever the last round's noise");
static_assert(
  [] {
      LoadCells cells{
        {1.0f, 1.0f, 1.0f, 1.0f}
      };
      Detail::feed(cells, {100, 100, 100, 100}, 16);
      cells.startTara();
      auto const forgotten = !cells.taraReady() && !cells.settled();
      Detail::feed(cells, {300, 300, 300, 300}, 15);
      auto const early = cells.taraReady();
      Detail::feed(cells, {300, 300, 300, 300}, 3);
      return forgotten && !early && cells.settled();
  }(),
  "a tara waits for means measured since it was asked for, and for a still scale");
static_assert(
  [] {
      LoadCells cells{
        {2.0f, 2.0f, 2.0f, 2.0f}
      };
      Detail::feed(cells, {5, 5, 5, 5}, 16);
      cells.tara();
      Detail::feed(cells, {6, 5, 5, 5}, 16);   // a count of noise is not a load
      return !cells.cornerRow().has_value();
  }(),
  "a scale without a load on it gives no calibration row");
static_assert(
  [] {
      LoadCells cells{
        {1.0f, 1.0f, 1.0f, 1.0f}
      };
      return !cells.add(0, 1) && !cells.add(2, 1) && cells.add(3, 1) && !cells.add(9, 1);
  }(),
  "the last cell completes a round, a channel past the cells is ignored");
static_assert(
  [] {
      LoadCells cells{
        {1.0f, 1.0f, 1.0f, 1.0f},
        0.0f
      };
      Detail::feed(cells, {250, 250, 250, 250}, 1);
      return cells.reading().numerical_value_in(mp_units::si::kilogram) == 1.0f;
  }(),
  "a reading converts to any mass unit; 4 cells x 250 counts x 1 g per count is 1 kg");
static_assert(
  [] {
      LoadCells cells{
        {1.0f, 1.0f, 1.0f, 1.0f}
      };
      Detail::feed(cells, {0, 0, 0, railCode}, 1);
      LoadCells fine{
        {1.0f, 1.0f, 1.0f, 1.0f}
      };
      Detail::feed(fine, {0, 0, 0, railCode - 1}, 1);
      return cells.overloaded() && !fine.overloaded();
  }(),
  "a cell at its rail is an overload");
static_assert(
  [] {
      // Cells of different sensitivity under a platform that puts 70 % of a corner load on
      // that corner's cell and 10 % on each of the others.
      constexpr Factors                truth{0.05f, 0.04f, 0.06f, 0.03f};
      constexpr float                  load = 500.0f;
      std::array<CornerRow, cellCount> rows{};
      for(std::size_t i = 0; i < cellCount; ++i) {
          for(std::size_t j = 0; j < cellCount; ++j) {
              rows[i][j] = (i == j ? 0.7f : 0.1f) * load / truth[j];
          }
      }
      auto const f = solveCorners(rows, load, 0.0f);
      if(!f) { return false; }
      for(std::size_t i = 0; i < cellCount; ++i) {
          if(!Detail::near((*f)[i], truth[i], truth[i] * 0.001f)) { return false; }
      }
      // What "the corner's cell alone" would have made of cell 0: 43 % too much.
      return Detail::near(load / rows[0][0], truth[0] / 0.7f, 0.0001f);
  }(),
  "four corner loads give the four factors, however the platform spreads them");
static_assert(
  [] {
      constexpr Factors                truth{0.05f, 0.04f, 0.06f, 0.03f};
      std::array<CornerRow, cellCount> rows{};
      for(std::size_t i = 0; i < cellCount; ++i) {
          for(std::size_t j = 0; j < cellCount; ++j) {
              float const carried = i == j ? 350.0f : 50.0f;
              float       reads   = carried;   // what straightens to it
              for(int n = 0; n < 5; ++n) { reads += carried - straightened(reads, cellCurve); }
              rows[i][j] = reads / truth[j];
          }
      }
      auto const f = solveCorners(rows, 500.0f);
      if(!f) { return false; }
      for(std::size_t i = 0; i < cellCount; ++i) {
          if(!Detail::near((*f)[i], truth[i], truth[i] * 0.0002f)) { return false; }
      }
      LoadCells cells{*f};
      cells.tara();
      Detail::feed(cells,
                   {roundHalfAway(rows[1][0]),
                    roundHalfAway(rows[1][1]),
                    roundHalfAway(rows[1][2]),
                    roundHalfAway(rows[1][3])},
                   2);
      return Detail::near(cells.reading().numerical_value_in(mp_units::si::gram), 500.0f, 0.2f);
  }(),
  "a calibration takes the cells' curve into account, and the load then reads right");
static_assert(
  [] {
      std::array<CornerRow, cellCount> rows{};
      for(auto& row : rows) { row = {2500.0f, 2500.0f, 2500.0f, 2500.0f}; }
      return !solveCorners(rows, 500.0f).has_value() && !solveCorners({}, 500.0f).has_value();
  }(),
  "placements that do not differ, or no loads at all, give no factors");
static_assert(
  [] {
      LoadCells cells{
        {0.05f, 0.05f, 0.05f, 0.05f}
      };
      Detail::feed(cells, {1000, 1000, 1000, 1000}, 16);
      cells.tara();
      cells.setZeroTracking(true);
      // The zero creeps by a count per cell every eight rounds: 0.2 g, 15 g over 600 rounds.
      for(int r = 0; r < 600; ++r) {
          auto const c = 1000 + (r / 8);
          Detail::feed(cells, {c, c, c, c}, 1);
      }
      auto const g = cells.reading().numerical_value_in(mp_units::si::gram);
      return g > -0.5f && g < 0.5f;
  }(),
  "zero tracking takes up a slow drift of the empty scale");
static_assert(
  [] {
      LoadCells cells{
        {0.05f, 0.05f, 0.05f, 0.05f}
      };
      Detail::feed(cells, {1000, 1000, 1000, 1000}, 16);
      cells.tara();
      cells.setZeroTracking(true);
      Detail::feed(cells, {1025, 1025, 1025, 1025}, 600);   // 5 g
      return Detail::near(cells.reading().numerical_value_in(mp_units::si::gram), 5.0f, 0.01f);
  }(),
  "zero tracking leaves a load alone");
#endif

}   // namespace Scale
