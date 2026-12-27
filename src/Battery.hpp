#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <kvasir/Control/Average.hpp>

/// How full the two alkaline AA cells are, from their voltage while the scale runs: a rough thing (the
/// maker's word: "at best a rough estimate"), so a symbol of three bars and a warning, no percentage.
/// Free of the SDK.
namespace Scale {

enum class Charge : std::uint8_t {
    unknown,   ///< not measured yet, or no battery voltage (a board without the divider)
    low,       ///< change them soon
    one,
    two,
    full,
};

class Battery {
public:
    /// Both cells in series, in millivolts. Energizer's Alkaline Handbook (2018): an LR6 discharged at
    /// 100 mA has given 15 of its 25 hours at 1.2 V, and 1.1 V under load is about 20 % left. The
    /// scale draws less than that, so its cells read a little higher for the same charge: not checked yet.
    static constexpr int full = 2'600;
    static constexpr int two  = 2'400;
    static constexpr int one  = 2'200;
    /// Cells recover while they rest: a bar comes back only this far above where it went.
    static constexpr int hysteresis = 60;
    /// Outside of this it is no pair of cells; a board without the divider gives 0 (BatteryAdc).
    static constexpr int leastPlausible = 1'000;
    static constexpr int mostPlausible  = 3'600;

    /// A measurement, in millivolts.
    constexpr void push(int millivolts) {
        if(millivolts < leastPlausible || millivolts > mostPlausible) {
            mean_.reset();
            charge_ = Charge::unknown;
            return;
        }
        mean_.push(millivolts);
        if(!mean_.full()) { return; }
        auto const now = levelOf(this->millivolts());
        if(charge_ == Charge::unknown || now < charge_) {
            charge_ = now;
        } else if(auto const sure = levelOf(this->millivolts() - hysteresis); sure > charge_) {
            charge_ = sure;
        }
    }

    [[nodiscard]] constexpr Charge charge() const { return charge_; }

    /// The mean of the last measurements; 0 before the first.
    [[nodiscard]] constexpr int millivolts() const { return mean_.average().value_or(0); }

private:
    [[nodiscard]] static constexpr Charge levelOf(int millivolts) {
        if(millivolts >= full) { return Charge::full; }
        if(millivolts >= two) { return Charge::two; }
        if(millivolts >= one) { return Charge::one; }
        return Charge::low;
    }

    Kvasir::Control::MovingAverage<int, 8> mean_{};
    Charge                                 charge_{Charge::unknown};
};

static_assert(
  [] {
      auto const fed = [](int millivolts, int times) {
          Battery b{};
          for(int i = 0; i < times; ++i) { b.push(millivolts); }
          return b.charge();
      };
      return fed(3'100, 7) == Charge::unknown && fed(3'100, 8) == Charge::full
          && fed(2'500, 8) == Charge::two && fed(2'300, 8) == Charge::one
          && fed(2'199, 8) == Charge::low && fed(1'100, 8) == Charge::low
          && fed(300, 20) == Charge::unknown && fed(3'900, 20) == Charge::unknown;
  }(),
  "the voltage gives the bars, once there are enough measurements");
static_assert(
  [] {
      Battery    b{};
      auto const feed = [&b](int millivolts) {
          for(int i = 0; i < 8; ++i) { b.push(millivolts); }
          return b.charge();
      };
      return feed(2'410) == Charge::two && feed(2'390) == Charge::one && feed(2'410) == Charge::one
          && feed(2'450) == Charge::one && feed(2'470) == Charge::two && feed(3'000) == Charge::full
          && feed(200) == Charge::unknown;
  }(),
  "a bar that went does not come back with the noise");

}   // namespace Scale
