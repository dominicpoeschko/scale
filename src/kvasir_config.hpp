#pragma once
// The image's config header: what the libraries look up by uc_log::Tag::User - the log sink and the log clock, both
// complete. uc_log/uc_log.hpp includes it first (UC_LOG_CONFIG_HEADER, set by target_configure_kvasir for
// src/kvasir_config.hpp), so every TU that logs sees the same specialisations before any log line. Never include
// uc_log/uc_log.hpp here, directly or through another header (that is a named #error).

#include "chip/atsam_common/DebuggerPresent.hpp"
#include "uc_log/LogClock.hpp"
#include "uc_log/RttLog.hpp"

namespace uc_log {
// The ISR log ring (uc_log/IsrPolicy.hpp): SysTick at level 0 never logs, so it is declared
// silent and gets no ring; the EIC at level 2 is then the only level whose ISRs could log and
// one ring serves it. Everything this firmware logs runs in thread context anyway - main's
// loop, Ad7124::turn() and AnalogSpi::turn(). Startup checks the list against it.
template<>
struct ComBackend<uc_log::Tag::User>
  : public uc_log::RttLog<Kvasir::Chip::DebuggerPresent,
                          uc_log::Rings<512, 256>,
                          IsrPolicy::SingleLevel<SilentLevels<0>>> {};
}   // namespace uc_log

#include <kvasir/Log/SystickLogClock.hpp>

namespace HW {
static constexpr auto clockSpeedValue = 48'000'000;

// Long enough never to wrap: the loop compares time points, and a clock that wrapped
// after an hour (what this used to be) stops every one of those comparisons working.
using SystickClock = Kvasir::Log::SystickLogClock<clockSpeedValue, 20>;
}   // namespace HW

namespace uc_log {
template<>
struct LogClock<uc_log::Tag::User> : public HW::SystickClock {};
}   // namespace uc_log
