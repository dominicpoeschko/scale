#pragma once

#include "Scale.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

/// The raw-code stream on the UART: one CSV line per round, for logging a load test on a PC.
namespace Scale {

/// A timestamp (int64, 20 characters with the sign), a comma and an int32 (11) per cell, a
/// comma and a uint32 (10), and the newline.
inline constexpr std::size_t maxCsvLine = 20 + (cellCount * 12) + 11 + 1;

/// `nanoseconds,code0,code1,code2,code3,missed\n` into `out`; returns the bytes used.
/// `missed` counts the conversions that were overwritten before they were taken: when it
/// steps, a code in that line is the one from the round before. It is the last column, so
/// what reads the first five still does.
[[nodiscard]] constexpr std::size_t csvLine(std::span<char,
                                                      maxCsvLine> out,
                                            std::int64_t          nanoseconds,
                                            std::span<std::int32_t const,
                                                      cellCount>  codes,
                                            std::uint32_t         missed) {
    auto*       p   = out.data();
    auto* const end = out.data() + out.size();
    p               = std::to_chars(p, end, nanoseconds).ptr;
    for(auto const code : codes) {
        *p++ = ',';
        p    = std::to_chars(p, end, code).ptr;
    }
    *p++ = ',';
    p    = std::to_chars(p, end, missed).ptr;
    *p++ = '\n';
    return static_cast<std::size_t>(p - out.data());
}

static_assert(
  [] {
      std::array<char, maxCsvLine>              buffer{};
      std::array<std::int32_t, cellCount> const codes{1, -2, 3, -8388608};
      auto const                                n = csvLine(buffer, 5, codes, 7);
      return std::string_view{buffer.data(), n} == "5,1,-2,3,-8388608,7\n";
  }(),
  "one line per round: time, the four codes, the missed count, newline");
static_assert(
  [] {
      std::array<char, maxCsvLine>              buffer{};
      std::array<std::int32_t, cellCount> const codes{INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN};
      return csvLine(buffer, INT64_MIN, codes, UINT32_MAX) == maxCsvLine;
  }(),
  "the longest line fits the buffer exactly");

}   // namespace Scale
