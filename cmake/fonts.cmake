# The faces this project carries. Called from both the target build (CMakeLists.txt) and the host build
# (host/CMakeLists.txt) so that the two render text from exactly the same tables. Sets SCALE_FONTS in the caller's scope
# to the list of font targets, for mcufont_add_library().
function(scale_fonts)

    # The reading: digits, '-', '.', space, the letters of Err ('.' because gfx::Text::Line insists on what its number
    # formatters can emit). Noto Sans has a plain 0 (Hack's has a dot) and digits of one width, so a changing digit does
    # not move the others.
    mcufont_generate(
        main_font
        FONT
        NotoSans-Bold.ttf
        SIZE
        110
        ITERATIONS
        5
        RANGES
        32
        45
        46
        48-57
        69
        114)

    # The same a little smaller, for a reading of five characters: -1000 and below.
    mcufont_generate(
        narrow_font
        FONT
        NotoSans-Bold.ttf
        SIZE
        104
        ITERATIONS
        5
        RANGES
        32
        45
        46
        48-57)

    # TARE and OFF, low enough to fit under the reading: see Screens.hpp.
    mcufont_generate(
        word_font
        FONT
        NotoSans-Bold.ttf
        SIZE
        28
        ITERATIONS
        5
        RANGES
        32
        45
        46
        48-57
        65
        69
        70
        79
        82
        84)

    # The calibration page. Run-length rather than BWFONT: gfx::Typeface reads the glyph count from the ranges' offset
    # tables, which a constant-width BW range leaves empty.
    mcufont_generate(
        sub_font
        FONT
        Hack-Bold.ttf
        SIZE
        12
        ITERATIONS
        5
        RANGES
        32-126)

    set(SCALE_FONTS
        main_font narrow_font word_font sub_font
        PARENT_SCOPE)
endfunction()
