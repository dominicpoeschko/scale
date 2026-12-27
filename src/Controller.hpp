#pragma once

#include "Scale.hpp"
#include "View.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <kvasir/Util/SelfTest.hpp>
#include <optional>

/// What the scale does, free of the SDK: conversions, button events and the time in, the
/// mode, a View and a few things for main() to carry out (Actions) out. main() is the
/// wiring; everything that decides is here, and tested by the static_asserts below.
namespace Scale {

enum class ButtonEvent : std::uint8_t { hit, releaseShort, longPress, releaseLong };

/// What main() has to do with the hardware after a call into the Controller.
struct Actions {
    bool round{};          ///< a round of conversions completed (the CSV line)
    bool redraw{};         ///< the screen changed: draw now, not at the next period
    bool clean{};          ///< a full panel refresh, against partial refresh ghosting
    bool save{};           ///< factors() are new: write them to flash
    bool holdPower{};      ///< latch the supply (again)
    bool sleepPanel{};     ///< put the panel to sleep: the supply is about to go
    bool releasePower{};   ///< let go of the supply
};

/// What the Controller has to know of the panel.
struct PanelState {
    bool idle{};     ///< nothing left to send or refresh
    bool failed{};   ///< failed now (it comes back by itself, so this is not for ever)
    bool asleep{};   ///< told so (Actions::sleepPanel), and done
};

class Controller {
public:
    /// Time since boot.
    using Time = std::chrono::milliseconds;

    /// A tara that has its means but no still scale by then is taken as it is.
    static constexpr Time taraTimeout{15'000};
    /// No round for this long is a fault of the ADC. Longer than its bring-up (start-up
    /// delay, reset, two internal calibrations) should take; if a board is slower than that,
    /// Err shows and goes away by itself with the first round.
    static constexpr Time adcTimeout{5'000};
    /// A button released this long after its long-press event enters calibration; released
    /// sooner, the scale switches off.
    static constexpr Time calibrationHold{2'000};
    /// Switching off: OFF shows and the scale runs on this long after the button's release. A click
    /// meanwhile switches it on again.
    static constexpr Time shutdownTime{3'000};
    /// That click begins with the button up at least this long: anything sooner is the contact
    /// bouncing as it is let go.
    static constexpr Time clickRest{300};
    /// The supply goes only with the button up this long: held, it supplies the scale itself.
    static constexpr Time buttonRest{500};
    /// A panel that will not sleep keeps the scale on no longer than this.
    static constexpr Time shutdownLimit{20'000};
    /// The press that switches on is under way this soon; a later one is not that press any more.
    static constexpr Time switchOnPress{500};
    /// A press shorter than this is a contact bouncing.
    static constexpr Time minPress{30};
    /// Nothing the button does counts for this long after calibration was entered.
    static constexpr Time calibrationGuard{300};
    /// No button and no change of the reading for this long: off.
    static constexpr Time autoOff{180'000};
    /// How long a hold() lasts: whoever wants the scale to stay on asks again before it is over,
    /// and one that was forgotten switches off all the same.
    static constexpr Time holdTime{600'000};

    /// `stored` is what flash holds; factors no scale can have are not used.
    constexpr explicit Controller(Factors const& stored,
                                  Time           now = Time{})
      : cells_{plausible(stored) ? stored : defaultFactors}
      , calibrated_{plausible(stored) && stored != defaultFactors}
      , lastRound_{now}
      , lastActivity_{now}
      , switchedOnAt_{now} {
        enterTaring_(now);
    }

    /// A conversion of cell `cell`.
    constexpr Actions conversion(std::size_t  cell,
                                 std::int32_t code,
                                 Time         now) {
        Actions a{};
        if(!cells_.add(cell, code)) { return a; }
        a.round    = true;
        lastRound_ = now;
        switch(mode_) {
        case Mode::taring:
            if(cells_.settled()) { finishTara_(a); }
            break;
        case Mode::weighing:
            {
                auto const before = reading_.rounded();
                reading_.update(grams_());
                if(reading_.rounded() != before) { lastActivity_ = now; }
            }
            break;
        case Mode::calibrating:
            if(calibrationZeroing_ && cells_.settled()) {
                cells_.tara();
                calibrationZeroing_ = false;
                a.redraw            = true;
            }
            break;
        case Mode::error:
            if(fault_ == Fault::adc) {   // it is back
                enterTaring_(now);
                a.redraw = true;
            }
            break;
        case Mode::off: break;
        }
        return a;
    }

    constexpr Actions button(ButtonEvent event,
                             Time        at) {
        Actions a{};
        if(event == ButtonEvent::hit) {
            buttonDown_ = true;
        } else if(event != ButtonEvent::longPress) {
            buttonDown_ = false;
            releasedAt_ = at;
        }
        if(poweredDown_) {
            // Still running, so not on the battery alone. A press is what switches a scale
            // on: start over.
            if(event == ButtonEvent::hit) {
                ignoreUntilRelease_ = true;
                hitAt_.reset();
                switchOnAgain_(at, a);
            }
            return a;
        }
        lastActivity_ = at;
        if(event == ButtonEvent::hit) {
            hitAt_      = at;
            clickBegun_ = powerOff_ && at >= releasedAt_ + clickRest;
            // the switch-on press was over before anything looked at the button
            if(at > switchedOnAt_ + switchOnPress) { ignoreUntilRelease_ = false; }
            return a;
        }
        bool const release = event != ButtonEvent::longPress;
        bool const bounce
          = event == ButtonEvent::releaseShort && hitAt_.has_value() && at - *hitAt_ < minPress;
        if(release) { hitAt_.reset(); }
        if(ignoreUntilRelease_) {
            ignoreUntilRelease_ = !release;
            return a;
        }
        if(powerOff_) {
            if(event == ButtonEvent::releaseShort && clickBegun_ && !bounce) {
                switchOnAgain_(at, a);
            }
            return a;
        }
        if(bounce || at < ignoreButtonsUntil_) { return a; }

        switch(event) {
        case ButtonEvent::hit: break;
        case ButtonEvent::releaseShort:
            if(mode_ == Mode::calibrating) {
                capture_(a);
            } else if(mode_ != Mode::off) {
                // A full refresh against partial refresh ghosting, and a new tara.
                enterTaring_(at);
                a.clean  = true;
                a.redraw = true;
            }
            break;
        case ButtonEvent::longPress:
            longPressAt_ = at;
            mode_        = Mode::off;
            offShown_    = false;
            a.redraw     = true;
            break;
        case ButtonEvent::releaseLong:
            if(mode_ != Mode::off) { break; }
            if(at > longPressAt_ + calibrationHold) {
                mode_               = Mode::calibrating;
                fault_              = Fault::none;
                calibrationCell_    = 0;
                calibrationZeroing_ = true;
                ignoreButtonsUntil_ = at + calibrationGuard;
                cells_.setZeroTracking(false);
                cells_.startTara();
                a.redraw = true;
            } else {
                startShutdown_(at);
            }
            break;
        }
        return a;
    }

    /// Once round the main loop.
    constexpr Actions tick(Time       now,
                           PanelState panel) {
        Actions a{};
        if(mode_ != Mode::off) {
            lit_ = true;
        } else if((offShown_ && (panel.idle || panel.asleep)) || panel.failed) {
            lit_ = false;
        }
        if(poweredDown_) { return a; }
        if(powerOff_) {
            if(buttonDown_ || now < releasedAt_ + buttonRest || now < shutdownAt_ + shutdownTime) {
                return a;
            }
            // E-paper keeps its picture without power: let go of the supply once OFF is on the
            // glass (or the panel is failed right now) and the panel sleeps.
            if(panel.asleep || now >= shutdownAt_ + shutdownLimit) {
                poweredDown_   = true;
                a.releasePower = true;
            } else if((offShown_ && panel.idle) || panel.failed) {
                a.sleepPanel = true;
            }
            return a;
        }
        if(mode_ == Mode::off) { return a; }   // the button is held: its release decides
        if(mode_ != Mode::error && now > lastRound_ + adcTimeout) {
            mode_    = Mode::error;
            fault_   = Fault::adc;
            a.redraw = true;
        }
        if(mode_ == Mode::taring && now > taraDeadline_ && cells_.taraReady()) { finishTara_(a); }
        if(holdUntil_ && now >= *holdUntil_) { endHold_(); }
        if(!holdUntil_ && now > lastActivity_ + autoOff) {
            mode_     = Mode::off;
            offShown_ = false;
            a.redraw  = true;
            startShutdown_(now);
        }
        return a;
    }

    /// Stay on for holdTime, auto-off or not; `freezeZero` keeps the zero where it is meanwhile.
    /// Refused (false) by a scale that is switching off.
    constexpr bool hold(Time now,
                        bool freezeZero) {
        if(mode_ == Mode::off) { return false; }
        holdUntil_  = now + holdTime;
        freezeZero_ = freezeZero;
        trackZero_();
        return true;
    }

    /// The end of a hold; auto-off counts from here.
    constexpr bool release(Time now) {
        if(mode_ == Mode::off) { return false; }
        endHold_();
        lastActivity_ = now;
        return true;
    }

    [[nodiscard]] constexpr Time holdLeft(Time now) const {
        return holdUntil_ && *holdUntil_ > now ? *holdUntil_ - now : Time{};
    }

    /// A new tara, as a short press gives, without its full panel refresh.
    constexpr bool tare(Time     now,
                        Actions& a) {
        if(mode_ != Mode::weighing && mode_ != Mode::taring) { return false; }
        enterTaring_(now);
        a.redraw = true;
        return true;
    }

    /// Factors from outside, written to flash with `store`. Refused when no scale can have them.
    constexpr bool useFactors(Factors const& factors,
                              bool           store,
                              Actions&       a) {
        if(mode_ == Mode::off || !plausible(factors)) { return false; }
        cells_.setFactors(factors);
        if(store) {
            calibrated_ = factors != defaultFactors;
            a.save      = true;
        }
        a.redraw = true;
        return true;
    }

    /// The OFF screen went to the panel.
    constexpr void offShown() { offShown_ = mode_ == Mode::off; }

    /// The LED: on until OFF is on the glass (or the panel cannot show it).
    [[nodiscard]] constexpr bool lit() const { return lit_; }

    [[nodiscard]] constexpr Mode mode() const { return mode_; }

    [[nodiscard]] constexpr Fault fault() const { return fault_; }

    [[nodiscard]] constexpr int shown() const { return reading_.rounded(); }

    [[nodiscard]] constexpr bool calibrated() const { return calibrated_; }

    [[nodiscard]] constexpr LoadCells const& cells() const { return cells_; }

    [[nodiscard]] constexpr Factors const& factors() const { return cells_.factors(); }

    [[nodiscard]] constexpr View view() const {
        View       v{};
        auto const g      = grams_();
        v.mode            = mode_;
        v.fault           = fault_;
        v.reading         = reading_.rounded();
        v.overload        = cells_.overloaded() || g > readingMax + 0.5f || g < readingMin - 0.5f;
        v.uncalibrated    = !calibrated_;
        v.readingTenths   = roundHalfAway(g * 10.0f);
        v.calibrationCell = static_cast<int>(calibrationCell_);
        v.calibrationZeroing = calibrationZeroing_;
        v.calibrationReady
          = !calibrationZeroing_ && cells_.settled() && cells_.cornerRow().has_value();
        for(std::size_t i = 0; i < cellCount; ++i) {
            v.cells[i] = {static_cast<int>(cells_.raw(i)),
                          roundHalfAway(cells_.mean(i)),
                          roundHalfAway(cells_.offset(i)),
                          roundHalfAway(cells_.factor(i) * 1'000'000.0f)};
        }
        return v;
    }

private:
    [[nodiscard]] constexpr float grams_() const {
        return cells_.reading().numerical_value_in(mp_units::si::gram);
    }

    constexpr void enterTaring_(Time now) {
        mode_         = Mode::taring;
        fault_        = Fault::none;
        taraDeadline_ = now + taraTimeout;
        cells_.setZeroTracking(false);
        cells_.startTara();
    }

    /// Out of a shutdown, however far it got.
    constexpr void switchOnAgain_(Time     now,
                                  Actions& a) {
        poweredDown_  = false;
        powerOff_     = false;
        lastRound_    = now;
        lastActivity_ = now;
        switchedOnAt_ = now;
        enterTaring_(now);
        a.holdPower = true;
        a.clean     = true;
        a.redraw    = true;
    }

    constexpr void startShutdown_(Time now) {
        powerOff_   = true;
        shutdownAt_ = now;
    }

    /// The zero follows a slow drift while weighing, unless a hold froze it.
    constexpr void trackZero_() {
        cells_.setZeroTracking(mode_ == Mode::weighing && !(holdUntil_ && freezeZero_));
    }

    constexpr void endHold_() {
        holdUntil_.reset();
        trackZero_();
    }

    constexpr void startWeighing_(Actions& a) {
        mode_    = Mode::weighing;
        reading_ = DisplayReading{};
        reading_.update(grams_());
        trackZero_();
        a.redraw = true;
    }

    constexpr void finishTara_(Actions& a) {
        cells_.tara();
        startWeighing_(a);
    }

    /// A short press in calibration: the load over this corner, if there is one and the
    /// scale stands still; after the fourth corner the factors.
    constexpr void capture_(Actions& a) {
        if(calibrationZeroing_ || !cells_.settled()) { return; }
        auto const row = cells_.cornerRow();
        if(!row) { return; }
        rows_[calibrationCell_] = *row;
        a.redraw                = true;
        if(++calibrationCell_ != cellCount) { return; }
        calibrationCell_ = 0;
        auto const f = solveCorners(rows_, calibrationLoad.numerical_value_in(mp_units::si::gram));
        if(f && plausible(*f)) {
            cells_.setFactors(*f);
            calibrated_ = true;
            a.save      = true;
            startWeighing_(a);
        } else {
            mode_  = Mode::error;
            fault_ = Fault::calibration;
        }
    }

    LoadCells                        cells_;
    DisplayReading                   reading_{};
    std::array<CornerRow, cellCount> rows_{};
    Mode                             mode_{Mode::taring};
    Fault                            fault_{Fault::none};
    std::size_t                      calibrationCell_{};
    bool                             calibrationZeroing_{};
    bool                             calibrated_;
    bool                             ignoreUntilRelease_{true};   // the press that switched on
    bool                             powerOff_{};
    bool                             offShown_{};
    bool                             lit_{true};
    bool                             poweredDown_{};
    bool                             freezeZero_{};
    bool                             buttonDown_{};
    bool                             clickBegun_{};   ///< the press under way may switch on again
    std::optional<Time>              hitAt_;
    std::optional<Time>              holdUntil_;
    Time                             lastRound_;
    Time                             lastActivity_;
    Time                             switchedOnAt_;
    Time                             releasedAt_{};
    Time                             shutdownAt_{};
    Time                             taraDeadline_{};
    Time                             longPressAt_{};
    Time                             ignoreButtonsUntil_{};
};

// The tests below run in one variant only (SELFTEST_VARIANT, kvasir/Util/SelfTest.hpp): they are much of the
// compile time.
#if KVASIR_SELFTEST
namespace Detail {
    /// A Controller with a clock and cells to drive it by: a round every 250 ms.
    struct Bench {
        static constexpr Controller::Time round{250};

        Controller       c;
        Controller::Time now{};
        Actions          seen{};   ///< every action so far, or-ed together
        PanelState       panel{.idle = true};

        constexpr explicit Bench(Factors const& stored = {0.05f,
                                                          0.05f,
                                                          0.05f,
                                                          0.05f})
          : c{stored} {}

        constexpr void note(Actions const& a) {
            seen.round |= a.round;
            seen.redraw |= a.redraw;
            seen.clean |= a.clean;
            seen.save |= a.save;
            seen.holdPower |= a.holdPower;
            seen.releasePower |= a.releasePower;
            seen.sleepPanel |= a.sleepPanel;
            if(a.sleepPanel) { panel = {.asleep = true}; }
            if(a.holdPower) { panel = {.idle = true}; }
        }

        constexpr void rounds(std::array<std::int32_t,
                                         cellCount> const& codes,
                              int                          n) {
            for(int r = 0; r < n; ++r) {
                now += round;
                for(std::size_t i = 0; i < cellCount; ++i) { note(c.conversion(i, codes[i], now)); }
                note(c.tick(now, panel));
            }
        }

        constexpr void idle(Controller::Time t) {
            now += t;
            note(c.tick(now, panel));
        }

        constexpr void press(Controller::Time held) {
            note(c.button(ButtonEvent::hit, now));
            if(held > Controller::Time{1000}) {
                note(c.button(ButtonEvent::longPress, now + Controller::Time{1000}));
                now += held;
                note(c.button(ButtonEvent::releaseLong, now));
            } else {
                now += held;
                note(c.button(ButtonEvent::releaseShort, now));
            }
        }

        /// Through power-up: the switch-on press let go, and the first tara.
        constexpr void start() {
            note(c.button(ButtonEvent::releaseShort, now));
            rounds({1000, 1000, 1000, 1000}, 20);
        }
    };
}   // namespace Detail

static_assert(
  [] {
      Detail::Bench b{};
      b.idle(Controller::Time{4'500});   // where the tara used to be taken, ADC or not
      auto const waiting = b.c.mode() == Mode::taring;
      b.idle(Controller::Time{1'000});
      return waiting && b.c.mode() == Mode::error && b.c.fault() == Fault::adc;
  }(),
  "without conversions there is no tara, and after AdcTimeout a fault");
static_assert(
  [] {
      Detail::Bench b{};
      b.idle(Controller::Time{6'000});
      b.rounds({1000, 1000, 1000, 1000}, 20);
      return b.c.mode() == Mode::weighing && b.c.shown() == 0;
  }(),
  "an ADC that comes back is tared and weighed with");
static_assert(
  [] {
      Detail::Bench b{};
      b.rounds({1000, 1000, 1000, 1000}, 15);
      auto const early = b.c.mode() == Mode::taring;
      b.rounds({1000, 1000, 1000, 1000}, 5);
      auto const zero = b.c.mode() == Mode::weighing && b.c.shown() == 0;
      b.rounds({1500, 1500, 1500, 1500}, 3);   // 4 x 500 counts x 0.05 g
      return early && zero && b.c.shown() == 100;
  }(),
  "tara waits for a full window of rounds, then the reading follows the load");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.rounds({1500, 1500, 1500, 1500}, 8);
      b.press(Controller::Time{200});
      auto const taring = b.c.mode() == Mode::taring && b.seen.clean;
      b.rounds({1500, 1500, 1500, 1500}, 20);
      return taring && b.c.mode() == Mode::weighing && b.c.shown() == 0;
  }(),
  "a short press is a full refresh and a new tara");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.seen = {};
      b.press(Controller::Time{5});
      return b.c.mode() == Mode::weighing && !b.seen.clean;
  }(),
  "a bouncing contact is not a press");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.press(Controller::Time{3'500});   // OFF shown on the way into calibration
      b.c.offShown();
      auto const calibrating = b.c.mode() == Mode::calibrating;
      b.rounds({1000, 1000, 1000, 1000}, 20);
      b.seen = {};
      b.press(Controller::Time{1'200});   // off -- let go before OFF was drawn again
      b.idle(Controller::shutdownTime);
      auto const held = b.c.mode() == Mode::off && !b.seen.sleepPanel;
      b.c.offShown();
      b.panel = {};   // drawn, but the refresh still runs
      b.idle(Controller::Time{10});
      auto const refreshing = !b.seen.sleepPanel;
      b.panel               = {.idle = true};
      b.idle(Controller::Time{10});
      auto const asked = b.seen.sleepPanel && !b.seen.releasePower;
      b.idle(Controller::Time{10});
      return calibrating && held && refreshing && asked && b.seen.releasePower;
  }(),
  "the supply is let go only after this OFF is on the glass, not an earlier one, and the panel "
  "sleeps");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.press(Controller::Time{1'200});
      b.c.offShown();
      b.seen = {};
      for(int i = 0; i < 5;
          ++i) {   // the contact bounces as the button is let go, and a last press
          b.idle(Controller::Time{100});
          b.press(Controller::Time{i == 4 ? 200 : 20});
      }
      auto const deaf = b.c.mode() == Mode::off && !b.seen.holdPower && !b.seen.clean;
      b.idle(Controller::Time{2'000});
      auto const running = !b.seen.sleepPanel;
      b.note(b.c.button(ButtonEvent::hit, b.now));
      b.idle(Controller::Time{5'000});
      auto const down = !b.seen.sleepPanel;   // the button is down, and supplies the scale
      b.note(b.c.button(ButtonEvent::releaseLong, b.now));
      b.idle(Controller::Time{100});
      auto const resting = !b.seen.sleepPanel;
      b.idle(Controller::buttonRest);
      b.idle(Controller::Time{10});
      return deaf && running && down && resting && b.seen.releasePower && b.c.mode() == Mode::off;
  }(),
  "switching off takes its time, deaf to a bouncing button, and waits for it to be let go");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      auto const on = b.c.lit();
      b.press(Controller::Time{1'200});
      b.idle(Controller::Time{10});
      auto const asked = b.c.lit();   // OFF is not drawn yet
      b.c.offShown();
      b.panel = {};
      b.idle(Controller::Time{10});
      auto const refreshing = b.c.lit();
      b.panel               = {.idle = true};
      b.idle(Controller::Time{10});
      auto const dark = !b.c.lit();
      b.idle(Controller::shutdownTime - Controller::Time{100});
      auto const running = !b.seen.sleepPanel && !b.c.lit();
      b.press(Controller::Time{200});
      b.idle(Controller::Time{10});
      return on && asked && refreshing && dark && running && b.c.lit();
  }(),
  "the LED goes out when OFF is on the glass, and comes back with a click");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.press(Controller::Time{1'200});
      b.panel = {.failed = true};
      b.idle(Controller::Time{10});
      return !b.c.lit();
  }(),
  "a panel that failed does not keep the LED on");
static_assert(
  [] {
      enum class End : std::uint8_t { on, off, neither };
      auto const click = [](Controller::Time after, Controller::Time held) {
          Detail::Bench b{};
          b.start();
          b.press(Controller::Time{1'200});
          b.c.offShown();
          b.seen = {};
          b.idle(after);
          b.press(held);
          auto const again = b.c.mode() == Mode::taring && b.seen.holdPower && b.seen.clean;
          b.rounds({1000, 1000, 1000, 1000}, 40);
          if(again && b.c.mode() == Mode::weighing && !b.seen.releasePower) { return End::on; }
          if(!again && b.c.mode() == Mode::off && b.seen.releasePower) { return End::off; }
          return End::neither;
      };
      return click(Controller::clickRest, Controller::Time{60}) == End::on
          && click(Controller::Time{2'000}, Controller::Time{200}) == End::on
          && click(Controller::shutdownTime, Controller::Time{200}) == End::on   // the panel sleeps
          && click(Controller::clickRest - Controller::Time{1}, Controller::Time{200}) == End::off
          && click(Controller::Time{2'000}, Controller::Time{20}) == End::off;
  }(),
  "a click while switching off switches on again, a bounce does not");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.press(Controller::Time{1'200});
      b.panel = {};   // never idle, never failed, never asleep
      b.idle(Controller::Time{19'000});
      auto const waiting = !b.seen.releasePower;
      b.idle(Controller::Time{2'000});
      return waiting && b.seen.releasePower;
  }(),
  "a panel that hangs does not keep the scale on");
static_assert(
  [] {
      Detail::Bench b{};
      b.rounds({1000, 1000, 1000, 1000}, 20);   // let go of before the button was looked at
      b.seen = {};
      b.press(Controller::Time{200});
      return b.seen.clean && b.c.mode() == Mode::taring;
  }(),
  "after a very short switch-on press the next press counts");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.press(Controller::Time{1'200});
      b.c.offShown();
      b.idle(Controller::shutdownTime);
      b.idle(Controller::Time{10});
      auto const down = b.seen.releasePower;
      b.seen          = {};
      b.rounds({1000, 1000, 1000, 1000}, 4);
      b.note(b.c.button(ButtonEvent::releaseShort, b.now));   // nothing but a press counts
      auto const quiet = !b.seen.holdPower && !b.seen.releasePower && b.c.mode() == Mode::off;
      b.press(Controller::Time{200});
      b.rounds({1000, 1000, 1000, 1000}, 20);
      return down && quiet && b.seen.holdPower && b.c.mode() == Mode::weighing;
  }(),
  "a scale that still runs after letting go of the supply starts over at the next press");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.rounds({1000, 1000, 1000, 1000}, 4 * 170);
      auto const on = b.c.mode() == Mode::weighing;
      b.rounds({1000, 1000, 1000, 1000}, 4 * 15);
      return on && b.c.mode() == Mode::off;
  }(),
  "three minutes without a press or a change of the reading switch the scale off");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      auto const held = b.c.hold(b.now, false);
      b.rounds({1000, 1000, 1000, 1000}, 4 * 590);
      auto const on = b.c.mode() == Mode::weighing;
      b.rounds({1000, 1000, 1000, 1000}, 4 * 15);
      return held && on && b.c.mode() == Mode::off && !b.c.hold(b.now, false);
  }(),
  "a held scale stays on past AutoOff, and one held once and forgotten switches off");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      static_cast<void>(b.c.hold(b.now, true));
      b.rounds({1004, 1004, 1004, 1004}, 100);   // 0.8 g: zero tracking would take it
      auto const frozen = b.c.cells().offset(0) == 1000.0f;
      static_cast<void>(b.c.release(b.now));
      b.rounds({1004, 1004, 1004, 1004}, 100);
      auto const tracked = b.c.cells().offset(0) > 1003.0f;
      b.rounds({1004, 1004, 1004, 1004}, 4 * 180);
      return frozen && tracked && b.c.mode() == Mode::off;
  }(),
  "a hold can freeze the zero; after its release the zero is tracked and AutoOff counts");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      Actions    a{};
      auto const refused = !b.c.useFactors({0.05f, 0.0f, 0.05f, 0.05f}, true, a) && !a.save
                        && b.c.factors() == Factors{0.05f, 0.05f, 0.05f, 0.05f};
      auto const tried   = b.c.useFactors({0.04f, 0.04f, 0.04f, 0.04f}, false, a) && !a.save;
      auto const stored  = b.c.useFactors({0.04f, 0.04f, 0.04f, 0.04f}, true, a) && a.save;
      b.rounds({1500, 1500, 1500, 1500}, 20);
      return refused && tried && stored && b.c.shown() == 80;
  }(),
  "factors from outside are checked, used, and saved only when asked for");
static_assert(
  [] {
      // Cells of 0.05, 0.04, 0.06 and 0.03 g per count under a platform that puts 70 % of a
      // corner load on that corner's cell; the scale starts with the placeholder factors.
      constexpr Factors truth{0.05f, 0.04f, 0.06f, 0.03f};
      Detail::Bench     b{defaultFactors};
      b.start();
      auto const placeholder = !b.c.calibrated();
      b.press(Controller::Time{3'500});
      b.press(Controller::Time{200});   // while the empty scale settles: nothing
      b.rounds({1000, 1000, 1000, 1000}, 20);
      b.press(Controller::Time{200});   // no load: nothing
      auto const waiting = b.c.view().calibrationCell == 0;
      for(std::size_t corner = 0; corner < cellCount; ++corner) {
          std::array<std::int32_t, cellCount> codes{};
          for(std::size_t j = 0; j < cellCount; ++j) {
              codes[j] = 1000 + roundHalfAway((corner == j ? 0.7f : 0.1f) * 500.0f / truth[j]);
          }
          b.rounds(codes, 3);
          b.press(Controller::Time{200});   // not settled yet: nothing
          if(b.c.view().calibrationCell != static_cast<int>(corner)) { return false; }
          b.rounds(codes, 20);
          if(!b.c.view().calibrationReady) { return false; }
          b.press(Controller::Time{200});
      }
      if(!(placeholder && waiting && b.seen.save && b.c.calibrated()
           && b.c.mode() == Mode::weighing))
      {
          return false;
      }
      for(std::size_t i = 0; i < cellCount; ++i) {
          if(!Detail::near(b.c.factors()[i], truth[i], truth[i] * 0.01f)) { return false; }
      }
      return b.c.shown() == 500;
  }(),
  "calibration: four corner loads, each taken when the scale stands still, give the factors");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.press(Controller::Time{3'500});
      b.rounds({1000, 1000, 1000, 1000}, 20);
      b.rounds({3500, 3500, 3500, 3500}, 20);   // the load in the middle, four times
      for(std::size_t corner = 0; corner < cellCount; ++corner) {
          b.press(Controller::Time{200});
          b.rounds({3500, 3500, 3500, 3500}, 20);
      }
      auto const refused = b.c.mode() == Mode::error && b.c.fault() == Fault::calibration
                        && !b.seen.save && b.c.factors() == Factors{0.05f, 0.05f, 0.05f, 0.05f};
      b.press(Controller::Time{200});
      return refused && b.c.mode() == Mode::taring;
  }(),
  "loads that do not tell the cells apart leave the factors alone");
static_assert(
  [] {
      constexpr auto nan = std::numeric_limits<float>::quiet_NaN();
      return !Controller{
               {0.05f, nan, 0.05f, 0.05f}
      }
                .calibrated()
          && Controller{{0.05f, nan, 0.05f, 0.05f}}.factors() == defaultFactors
          && !Controller{defaultFactors}.calibrated()
          && Controller{{0.05f, 0.05f, 0.05f, 0.05f}}.calibrated();
  }(),
  "factors from flash that no scale can have are not used");
static_assert(
  [] {
      Detail::Bench b{};
      b.start();
      b.rounds({1000, 1000, 1000, railCode}, 3);
      return b.c.view().overload;
  }(),
  "a cell at its rail shows as an overload, not as a weight");
#endif

}   // namespace Scale
