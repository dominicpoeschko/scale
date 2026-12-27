/// Replays a recording of the UART stream (Telemetry.hpp: `nanoseconds,code0..code3[,missed]`
/// per round) through the firmware's own Scale::Controller, and prints what the scale would
/// have shown: the tool for tuning the filter constants of Scale.hpp, and for comparing ADC
/// filter settings, without the board.
///
///   replay_csv recording.csv [f0 f1 f2 f3]     factors in g per count (default 0.05 each)
///
/// Output, one line per round: seconds, the unfiltered sum in grams, the filtered reading,
/// what the display shows, the mode, stable. After it a summary of the weighing rounds.
#include "Controller.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>

namespace {

struct Round {
    std::int64_t                               nanoseconds{};
    std::array<std::int32_t, Scale::cellCount> codes{};
};

bool parse(std::string_view line,
           Round&           round) {
    auto field = [&line](auto& value) {
        auto const end    = line.find(',');
        auto const text   = line.substr(0, end);
        auto const result = std::from_chars(text.data(), text.data() + text.size(), value);
        line = end == std::string_view::npos ? std::string_view{} : line.substr(end + 1);
        return result.ec == std::errc{} && !text.empty();
    };
    if(!field(round.nanoseconds)) { return false; }
    for(auto& code : round.codes) {
        if(!field(code)) { return false; }
    }
    return true;
}

char const* name(Scale::Mode mode) {
    switch(mode) {
    case Scale::Mode::taring:      return "taring";
    case Scale::Mode::weighing:    return "weighing";
    case Scale::Mode::calibrating: return "calibrating";
    case Scale::Mode::off:         return "off";
    case Scale::Mode::error:       return "error";
    }
    return "?";
}

}   // namespace

int main(int    argc,
         char** argv) {
    if(argc != 2 && argc != 6) {
        std::fprintf(stderr, "usage: replay_csv recording.csv [f0 f1 f2 f3]\n");
        return 2;
    }
    Scale::Factors factors{0.05f, 0.05f, 0.05f, 0.05f};
    if(argc == 6) {
        for(std::size_t i = 0; i < Scale::cellCount; ++i) { factors[i] = std::stof(argv[2 + i]); }
    }
    std::ifstream in{argv[1]};
    if(!in) {
        std::fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }

    Scale::Controller scale{factors};
    // The switch-on press let go: from here a button would count.
    static_cast<void>(scale.button(Scale::ButtonEvent::releaseShort, Scale::Controller::Time{}));

    std::printf("seconds,sum_g,reading_g,shown,mode,stable\n");
    std::string  line{};
    std::int64_t first = -1;
    std::size_t  n     = 0;
    double       sum = 0.0, squares = 0.0, low = 0.0, high = 0.0;
    while(std::getline(in, line)) {
        Round round{};
        if(!parse(line, round)) { continue; }
        if(first < 0) { first = round.nanoseconds; }
        // Auto-off has no place in a replay: the recording is as long as it is.
        auto const now = Scale::Controller::Time{(round.nanoseconds - first) / 1'000'000};
        for(std::size_t i = 0; i < Scale::cellCount; ++i) {
            static_cast<void>(scale.conversion(i, round.codes[i], now));
        }
        auto const& cells = scale.cells();
        float       raw   = 0.0f;
        for(std::size_t i = 0; i < Scale::cellCount; ++i) {
            raw += Scale::straightened((static_cast<float>(cells.raw(i)) - cells.offset(i))
                                         * cells.factor(i),
                                       Scale::cellCurve);
        }
        auto const reading
          = static_cast<double>(cells.reading().numerical_value_in(mp_units::si::gram));
        std::printf("%.3f,%.3f,%.3f,%d,%s,%d\n",
                    static_cast<double>(round.nanoseconds - first) / 1e9,
                    static_cast<double>(raw),
                    reading,
                    scale.shown(),
                    name(scale.mode()),
                    cells.stable() ? 1 : 0);
        if(scale.mode() == Scale::Mode::weighing) {
            low  = n == 0 ? reading : std::min(low, reading);
            high = n == 0 ? reading : std::max(high, reading);
            sum += reading;
            squares += reading * reading;
            ++n;
        }
    }
    if(n == 0) {
        std::fprintf(stderr, "no weighing rounds: the recording is shorter than a tara\n");
        return 1;
    }
    auto const mean = sum / static_cast<double>(n);
    auto const var  = std::max(0.0, (squares / static_cast<double>(n)) - (mean * mean));
    std::fprintf(stderr,
                 "%zu weighing rounds: reading mean %.3f g, sigma %.3f g, min %.3f, max %.3f\n",
                 n,
                 mean,
                 std::sqrt(var),
                 low,
                 high);
    return 0;
}
