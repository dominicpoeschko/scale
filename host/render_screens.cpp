/// Renders every screen of the scale to a BMP, as the e-paper panel shows it (black ink on
/// white), and checks the layout: the reading screens keep out of the side margins -- the
/// widest readings the clamp lets through included. The
/// static_asserts of Filters.hpp, Scale.hpp, Controller.hpp and Telemetry.hpp are compiled
/// into this too.
///
///   render_screens [--out DIR]      the frames go to DIR (default: frames)
#include "Controller.hpp"
#include "Filters.hpp"
#include "Scale.hpp"
#include "Screens.hpp"
#include "Telemetry.hpp"
#include "gfx/Canvas.hpp"
#include "gfx/Color.hpp"
#include "gfx/host/Bmp.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Case {
    std::string_view name;
    Scale::View      view;
    bool             inkExpected;
    bool             checkMargins;
};

Scale::View view(Scale::Mode mode,
                 int         reading = 0) {
    Scale::View v{};
    v.mode    = mode;
    v.reading = reading;
    return v;
}

Scale::View charged(Scale::Mode   mode,
                    int           reading,
                    Scale::Charge charge) {
    Scale::View v = view(mode, reading);
    v.charge      = charge;
    return v;
}

Scale::View overload() {
    Scale::View v = view(Scale::Mode::weighing, Scale::DisplayReading::highest);
    v.overload    = true;
    return v;
}

Scale::View uncalibrated() {
    Scale::View v  = view(Scale::Mode::weighing, 1234);
    v.uncalibrated = true;
    return v;
}

Scale::View error(Scale::Fault fault) {
    Scale::View v = view(Scale::Mode::error);
    v.fault       = fault;
    return v;
}

Scale::View calibration(bool zeroing,
                        bool ready) {
    Scale::View v        = view(Scale::Mode::calibrating);
    v.calibrationZeroing = zeroing;
    v.calibrationReady   = ready;
    v.cells              = {
      {{-8388608, 412345, 410020, 2700},
       {123456, 123000, 120001, 2711},
       {-2048, -1990, -2100, 2698},
       {7, 3, 0, 999999}}
    };
    v.readingTenths   = 12345;
    v.calibrationCell = 2;
    return v;
}

}   // namespace

int main(int    argc,
         char** argv) {
    std::filesystem::path out = "frames";
    for(int i = 1; i + 1 < argc; ++i) {
        if(std::string_view{argv[i]} == "--out") { out = argv[i + 1]; }
    }
    std::filesystem::create_directories(out);

    std::array const cases{
      Case{"taring", view(Scale::Mode::taring), true, true},
      Case{"weighing", view(Scale::Mode::weighing, 1234), true, true},
      Case{"weighing_max", view(Scale::Mode::weighing, Scale::DisplayReading::highest), true, true},
      Case{"weighing_min", view(Scale::Mode::weighing, Scale::DisplayReading::lowest), true, true},
      Case{"weighing_big_lowest", view(Scale::Mode::weighing, -999), true, true},
      Case{"weighing_zero", view(Scale::Mode::weighing, 0), true, true},
      Case{"weighing_overload", overload(), true, true},
      Case{"weighing_uncalibrated", uncalibrated(), true, true},
      Case{"calibrating", calibration(false, true), true, false},
      Case{"calibrating_zeroing", calibration(true, false), true, false},
      Case{"calibrating_wait", calibration(false, false), true, false},
      Case{"error_adc", error(Scale::Fault::adc), true, true},
      Case{"error_calibration", error(Scale::Fault::calibration), true, true},
      Case{"battery_full", charged(Scale::Mode::weighing, 9999, Scale::Charge::full), true, true},
      Case{"battery_two", charged(Scale::Mode::weighing, -999, Scale::Charge::two), true, true},
      Case{"battery_one", charged(Scale::Mode::weighing, -9999, Scale::Charge::one), true, true},
      Case{"battery_low", charged(Scale::Mode::weighing, 9999, Scale::Charge::low), true, true},
      Case{"battery_taring", charged(Scale::Mode::taring, 0, Scale::Charge::two), true, true},
      Case{"off", view(Scale::Mode::off), true, true},
    };

    constexpr int w      = Scale::screenWidth;
    constexpr int h      = Scale::screenHeight;
    constexpr int guard  = Scale::margin / 2;
    int           failed = 0;

    for(auto const& k : cases) {
        gfx::MonoCanvas<w, h, Scale::ScreenTraits> canvas{};
        Scale::draw(canvas, k.view);

        std::vector<gfx::Rgb565> pixels{};
        pixels.reserve(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
        int  ink      = 0;
        bool inMargin = false;
        for(int y = 0; y < h; ++y) {
            for(int x = 0; x < w; ++x) {
                bool const on = canvas.load(x, y).on;
                pixels.push_back(on ? gfx::Colors::black : gfx::Colors::white);
                if(on) {
                    ++ink;
                    inMargin = inMargin || x < guard || x >= w - guard;
                }
            }
        }

        auto const path    = (out / (std::string{k.name} + ".bmp")).string();
        bool const written = gfx::host::writeBmp(path, w, h, pixels);
        bool const inkOk   = k.inkExpected ? ink > 0 : ink == 0;
        bool const margins = !k.checkMargins || !inMargin;
        bool const ok      = written && inkOk && margins;
        std::printf("%-22.*s %s  ink %5d%s%s%s\n",
                    static_cast<int>(k.name.size()),
                    k.name.data(),
                    ok ? "ok  " : "FAIL",
                    ink,
                    written ? "" : "  (not written)",
                    inkOk ? "" : "  (ink unexpected)",
                    margins ? "" : "  (drawn into the margin)");
        if(!ok) { ++failed; }
    }

    std::printf("%s -> %s\n", failed == 0 ? "screens ok" : "SCREENS FAILED", out.string().c_str());
    return failed == 0 ? 0 : 1;
}
