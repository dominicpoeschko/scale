/// The debugger's block (Service.hpp) driven the way tools/calibrate.py does it: arguments, then the
/// request, then the answer.
#include "Service.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace {

namespace Service = Scale::Service;
using Time        = Scale::Controller::Time;

int failed = 0;

void check(bool        ok,
           char const* what) {
    if(!ok) {
        std::printf("FAIL %s\n", what);
        ++failed;
    }
}

struct Bench {
    Scale::Controller scale{
      {0.05f, 0.05f, 0.05f, 0.05f}
    };
    Service::Block block{};
    Time           now{};
    std::uint32_t  sequence{};
    bool           saved{};

    void turn(bool round) {
        saved = Service::serve(block, scale, now).save || saved;
        Service::publish(block, scale, now, round);
    }

    void rounds(std::int32_t code,
                int          n) {
        for(int r = 0; r < n; ++r) {
            now += Time{250};
            bool round = false;
            for(std::size_t i = 0; i < Scale::cellCount; ++i) {
                round = scale.conversion(i, code + static_cast<std::int32_t>(i), now).round;
            }
            static_cast<void>(scale.tick(now, {.idle = true}));
            turn(round);
        }
    }

    bool ask(Service::Command      command,
             Scale::Factors const& arguments = {}) {
        for(std::size_t i = 0; i < Scale::cellCount; ++i) {
            block.arguments[i] = std::bit_cast<std::uint32_t>(arguments[i]);
        }
        std::uint32_t const request = (++sequence << 8U) | static_cast<std::uint32_t>(command);
        block.request               = request;
        turn(false);
        check(block.answer == request, "every request is answered");
        return block.result == static_cast<std::uint32_t>(Service::Result::done);
    }
};

float asFloat(Service::Block::Word& word) {
    std::uint32_t const w = word;
    return std::bit_cast<float>(w);
}

}   // namespace

int main() {
    Bench b{};
    b.rounds(1000, 20);
    check(b.block.magic == Service::magic, "the block says what it is");
    check(b.block.rounds == 20, "rounds counted");
    auto& last = b.block.ring[19 % Service::ringRounds];
    check(last[0] == 5000 && last[1] == 1000 && last[4] == 1003, "the ring holds time and codes");
    check(b.block.holdLeftMs == 0, "not held");

    check(b.ask(Service::Command::hold), "hold");
    check(b.block.holdLeftMs == 600'000, "held for ten minutes");
    b.rounds(1000, 4 * 400);
    check(b.scale.mode() == Scale::Mode::weighing, "still on past auto-off");
    check(b.ask(Service::Command::release) && b.block.holdLeftMs == 0, "released");

    check(b.ask(Service::Command::tryFactors, {0.04f, 0.04f, 0.04f, 0.04f}) && !b.saved, "tried");
    check(asFloat(b.block.factors[2]) == 0.04f, "and published");
    check(!b.ask(Service::Command::storeFactors, {0.04f, 0.0f, 0.04f, 0.04f}) && !b.saved,
          "factors no scale can have are refused");
    check(b.ask(Service::Command::storeFactors, {0.04f, 0.04f, 0.04f, 0.04f}) && b.saved, "stored");

    b.rounds(1500, 20);
    check(asFloat(b.block.grams) > 79.9f && asFloat(b.block.grams) < 80.1f, "the reading");
    check(b.ask(Service::Command::tare), "tare");
    b.rounds(1500, 20);
    check(asFloat(b.block.grams) == 0.0f, "is zero after it");

    b.block.request = 0xFFU;
    b.turn(false);
    check(b.block.answer == 0xFFU
            && b.block.result == static_cast<std::uint32_t>(Service::Result::refused),
          "an unknown command is refused");
    std::printf(failed == 0 ? "service: ok\n" : "service: %d failed\n", failed);
    return failed == 0 ? 0 : 1;
}
