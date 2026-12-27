#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <kvasir/Control/Average.hpp>
#include <optional>
#include <span>
#include <type_traits>

/// The small signal helpers the scale needs, constexpr and tested by the static_asserts
/// below: they compile into every build, host and target, so a broken one does not build.
namespace Scale {

/// The mean of the last N samples is Kvasir::Control::MovingAverage (kvasir/Control/Average.hpp).
using Kvasir::Control::MovingAverage;

/// Round half away from zero: 2.5 is 3 and -2.5 is -3, and -4.6 is -5 (a plain cast says
/// -4). NaN is 0 and a value beyond int's range its nearest end.
[[nodiscard]] constexpr int roundHalfAway(float v) {
    if(v != v) { return 0; }
    auto const limited = std::clamp(v, -2'147'483'520.0f, 2'147'483'520.0f);
    return static_cast<int>(limited < 0.0f ? limited - 0.5f : limited + 0.5f);
}

static_assert(roundHalfAway(-5.0f) == -5 && roundHalfAway(-4.6f) == -5
              && roundHalfAway(-4.4f) == -4);
static_assert(roundHalfAway(2.5f) == 3 && roundHalfAway(-2.5f) == -3 && roundHalfAway(-0.4f) == 0);
static_assert(roundHalfAway(1e20f) > 2'000'000'000 && roundHalfAway(-1e20f) < -2'000'000'000);

/// Follows a noisy signal: smooth while it holds still, quick when it steps.
///
/// At rest it is an exponential mean (weight `Alpha` on the new sample). A sample further
/// than `Step` from the mean is first taken for a spike and left out; a second one on the
/// same side is a step, and the mean jumps to it -- and keeps jumping while the signal is
/// still on the move, so a weight put on the scale shows after two rounds rather than after
/// a whole averaging window. A ramp cannot lag by more than `Step` for the same reason.
///
/// quietRounds() counts the rounds in a row whose sample stayed within `Quiet` of the mean:
/// what "the scale stands still" means to tara, calibration and zero tracking.
template<float Alpha, float Step, float Quiet>
class AdaptiveFilter {
public:
    constexpr void push(float x) {
        if(x != x) { return; }
        if(!valid_) {
            reset(x);
            return;
        }
        auto const delta = x - value_;
        auto const dev   = delta < 0.0f ? -delta : delta;
        if(dev > Step) {
            auto const side = static_cast<std::int8_t>(delta < 0.0f ? -1 : 1);
            quiet_          = 0;
            if(moving_ || outlierSide_ == side) {
                value_       = x;
                moving_      = true;
                outlierSide_ = 0;
            } else {
                outlierSide_ = side;
            }
            return;
        }
        moving_      = false;
        outlierSide_ = 0;
        value_ += Alpha * delta;
        if(dev <= Quiet) {
            if(quiet_ < maxQuiet) { ++quiet_; }
        } else {
            quiet_ = 0;
        }
    }

    /// Start over at `v`, with no quiet rounds to its name.
    constexpr void reset(float v) {
        value_       = v;
        valid_       = true;
        moving_      = false;
        outlierSide_ = 0;
        quiet_       = 0;
    }

    /// Move the mean by `d` without disturbing anything else: the zero moved, not the load.
    constexpr void shift(float d) { value_ += d; }

    [[nodiscard]] constexpr float value() const { return value_; }

    [[nodiscard]] constexpr bool valid() const { return valid_; }

    [[nodiscard]] constexpr std::uint16_t quietRounds() const { return quiet_; }

private:
    static constexpr std::uint16_t maxQuiet = 0xFFFF;

    float         value_{};
    std::uint16_t quiet_{};
    std::int8_t   outlierSide_{};
    bool          valid_{};
    bool          moving_{};
};

static_assert(
  [] {
      AdaptiveFilter<0.125f, 2.0f, 1.0f> f{};
      for(int i = 0; i < 8; ++i) { f.push(0.0f); }
      f.push(500.0f);   // could be a spike: held back
      auto const held = f.value() == 0.0f;
      f.push(500.0f);   // twice on the same side: a step
      return held && f.value() == 500.0f && f.quietRounds() == 0;
  }(),
  "a step shows after two rounds");
static_assert(
  [] {
      AdaptiveFilter<0.125f, 2.0f, 1.0f> f{};
      for(int i = 0; i < 8; ++i) { f.push(10.0f); }
      f.push(900.0f);
      f.push(10.0f);
      f.push(-900.0f);
      f.push(10.0f);
      return f.value() == 10.0f;
  }(),
  "single spikes, and two on opposite sides, are left out");
static_assert(
  [] {
      AdaptiveFilter<0.125f, 2.0f, 1.0f> f{};
      f.push(0.0f);
      f.push(100.0f);
      f.push(300.0f);   // still moving: followed at once
      f.push(500.0f);
      return f.value() == 500.0f;
  }(),
  "a load still settling is followed round by round");
static_assert(
  [] {
      AdaptiveFilter<0.125f, 2.0f, 1.0f> f{};
      f.push(0.0f);
      float x = 0.0f;
      for(int i = 0; i < 200; ++i) {
          x += 0.9f;   // slower than a step per round
          f.push(x);
      }
      auto const lag = x - f.value();
      return lag >= 0.0f && lag <= 2.0f + 0.9f;
  }(),
  "a ramp lags by no more than a step");
static_assert(
  [] {
      AdaptiveFilter<0.125f, 2.0f, 1.0f> f{};
      f.push(100.0f);
      for(int i = 0; i < 40; ++i) { f.push(i % 2 == 0 ? 100.6f : 99.4f); }
      auto const v = f.value();
      return v > 99.8f && v < 100.2f && f.quietRounds() == 40;
  }(),
  "noise at rest is smoothed, and counts as quiet");

/// A whole number for a display: clamped to [Min, Max], and moving only when the value is
/// more than `Hysteresis` past the rounding boundary of what is shown, so noise at x.5 does
/// not flicker -- while what is shown is never further than 0.5 + Hysteresis from the value.
/// The first value is rounded as it is; NaN is ignored.
template<float Min, float Max, float Hysteresis>
class StableReading {
public:
    static constexpr int lowest  = roundHalfAway(Min);
    static constexpr int highest = roundHalfAway(Max);

    constexpr void update(float v) {
        if(v != v) { return; }
        auto const next   = std::clamp(v, Min, Max);
        auto const centre = static_cast<float>(shown_);
        auto const reach  = 0.5f + Hysteresis;
        if(!valid_ || next > centre + reach || next < centre - reach) {
            shown_ = roundHalfAway(next);
            valid_ = true;
        }
    }

    [[nodiscard]] constexpr int rounded() const { return shown_; }

private:
    int  shown_{};
    bool valid_{};
};

static_assert(
  [] {
      StableReading<-999.0f, 9999.0f, 0.2f> r{};
      r.update(10.0f);
      r.update(10.6f);   // past 10.5, but not by more than the hysteresis: stays
      auto const held = r.rounded() == 10;
      r.update(10.8f);
      return held && r.rounded() == 11;
  }(),
  "the reading holds inside the hysteresis and follows outside it");
static_assert(
  [] {
      StableReading<-999.0f, 9999.0f, 0.2f> r{};
      r.update(10.5f);   // shows 11
      r.update(10.01f);
      return r.rounded() == 10;
  }(),
  "what is shown is never a whole gram off");
static_assert(
  [] {
      StableReading<-999.0f, 9999.0f, 0.2f> r{};
      r.update(-20000.0f);
      auto const low = r.rounded() == -999;
      r.update(123456.0f);
      return low && r.rounded() == 9999;
  }(),
  "the reading is clamped at both ends");
static_assert(
  [] {
      StableReading<-999.0f, 9999.0f, 0.2f> r{};
      r.update(-5.0f);
      auto const minus = r.rounded() == -5;
      r.update(-4.6f);
      return minus && r.rounded() == -5;
  }(),
  "a negative reading rounds to itself, not towards zero");

}   // namespace Scale
