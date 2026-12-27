#pragma once

#include "Controller.hpp"
#include "Scale.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

/// The debugger's way into the running scale, free of the SDK: a block of words in RAM that
/// tools/calibrate.py reads and writes through the probe while the core runs. It keeps the scale
/// on, tares it, gives it calibration factors and reads every round's raw codes.
namespace Scale::Service {

/// What the low byte of Block::request asks for. The rest of the word is a sequence number, so the
/// same command twice is two requests.
enum class Command : std::uint8_t {
    none         = 0,
    hold         = 1,   ///< stay on for Controller::holdTime; arguments[0] != 0: zero tracking off
    release      = 2,   ///< the end of the hold
    tare         = 3,
    tryFactors   = 4,   ///< arguments: four floats; used until the next power-off
    storeFactors = 5,   ///< the same, and written to flash
};

enum class Result : std::uint8_t { done = 0, refused = 1 };

/// Rounds the block holds: four seconds of them, so a tool that looks once a second misses none.
inline constexpr std::size_t ringRounds = 16;

/// Tells a scale with this block from anything else, and one layout from the next.
inline constexpr std::uint32_t magic = 0x5CA1'E001;

/// Words only, each read and written whole. The layout is tools/calibrate.py's too.
struct Block {
    using Word = std::uint32_t volatile;

    Word magic{};
    // the tool's: the arguments first, then the request
    Word                        request{};
    std::array<Word, cellCount> arguments{};
    // the scale's: the result first, then the request it belongs to
    Word                        answer{};
    Word                        result{};
    Word                        holdLeftMs{};
    Word                        mode{};
    Word                        rounds{};   ///< since power-up; written after the ring's entry
    Word                        grams{};    ///< a float, like the offsets and the factors
    std::array<Word, cellCount> offsets{};
    std::array<Word, cellCount> factors{};
    /// Round n is at n % ringRounds: milliseconds since boot, then the cells' codes.
    std::array<std::array<Word, cellCount + 1>, ringRounds> ring{};
};

static_assert(sizeof(Block) == (20 + (ringRounds * (cellCount + 1))) * 4);

/// Carries out a request the block holds, if there is a new one.
[[nodiscard]] inline Actions serve(Block&           block,
                                   Controller&      scale,
                                   Controller::Time now) {
    Actions             actions{};
    std::uint32_t const request = block.request;
    if(request == block.answer) { return actions; }

    Factors factors{};
    for(std::size_t i = 0; i < cellCount; ++i) {
        std::uint32_t const word = block.arguments[i];
        factors[i]               = std::bit_cast<float>(word);
    }
    bool done = false;
    switch(static_cast<Command>(request & 0xFFU)) {
    case Command::none: break;
    case Command::hold:
        {
            std::uint32_t const freeze = block.arguments[0];
            done                       = scale.hold(now, freeze != 0);
        }
        break;
    case Command::release:    done = scale.release(now); break;
    case Command::tare:       done = scale.tare(now, actions); break;
    case Command::tryFactors:
    case Command::storeFactors:
        done = scale.useFactors(factors,
                                static_cast<Command>(request & 0xFFU) == Command::storeFactors,
                                actions);
        break;
    }
    block.result = static_cast<std::uint32_t>(done ? Result::done : Result::refused);
    block.answer = request;
    return actions;
}

/// What the tool sees: once a loop turn, `round` when a round of conversions completed in it.
inline void publish(Block&            block,
                    Controller const& scale,
                    Controller::Time  now,
                    bool              round) {
    auto const& cells = scale.cells();
    if(round) {
        std::uint32_t const n     = block.rounds;
        auto&               entry = block.ring[n % ringRounds];
        entry[0]                  = static_cast<std::uint32_t>(now.count());
        for(std::size_t i = 0; i < cellCount; ++i) {
            entry[i + 1] = std::bit_cast<std::uint32_t>(cells.raw(i));
        }
        block.rounds = n + 1U;
    }
    for(std::size_t i = 0; i < cellCount; ++i) {
        block.offsets[i] = std::bit_cast<std::uint32_t>(cells.offset(i));
        block.factors[i] = std::bit_cast<std::uint32_t>(cells.factor(i));
    }
    block.grams
      = std::bit_cast<std::uint32_t>(cells.reading().numerical_value_in(mp_units::si::gram));
    block.holdLeftMs = static_cast<std::uint32_t>(scale.holdLeft(now).count());
    block.mode       = static_cast<std::uint32_t>(scale.mode());
    block.magic      = magic;
}

}   // namespace Scale::Service
