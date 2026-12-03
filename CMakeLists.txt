cmake_minimum_required(VERSION 3.23)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(AudioPluginHost2 VERSION 0.0.1)
# git clone --depth 10 -b develop https://github.com/juce-framework/JUCE.git
set(JUCE_AVAILABLE True)
if (JUCE_AVAILABLE)
add_subdirectory(libs//JUCE)
endif()

include_directories(
    libs/clap/include
    libs/clap-helpers/include
    libs/choc/choc
    libs/sst-basic-blocks/include
    libs/sst-cpputils/include
    libs/fmt/include
    libs/sst-filters/include
    libs/tuning-library/include
    libs/sqlite
    # libs/sst-effects/include
    # libs/sst-waveshapers
    # libs/oscpkt
    libs/simde
    # libs/thread-pool/include
    libs/sst-basic-blocks/libs
    libs/airwindows_limited
    libs/airwindows_limited/plugins
    libs/signalsmith-stretch
    libs/signalsmith-linear/include
)

add_subdirectory(libs/fmt)

include(FetchContent)

set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(libs/zlib)

# Tell libpng where to find zlib
# set(ZLIB_ROOT "C:/develop/nephos/build/libs/zlib" CACHE PATH "" FORCE)
set(ZLIB_INCLUDE_DIR "libs/zlib")
# Build libpng
set(PNG_SHARED OFF CACHE BOOL "" FORCE)
set(PNG_STATIC ON CACHE BOOL "" FORCE)
set(PNG_TESTS OFF CACHE BOOL "" FORCE)
set(PNG_TOOLS OFF CACHE BOOL "" FORCE)

add_subdirectory(libs/libpng)

add_library(SQLITE libs/sqlite/sqlite3.c)

add_library(AWLIMITED
    libs/airwindows_limited/airwin_consolidated_base.cpp
    libs/airwindows_limited/plugins/BezEQ.cpp
    libs/airwindows_limited/plugins/BezEQProc.cpp
    libs/airwindows_limited/plugins/HipCrush.cpp
    libs/airwindows_limited/plugins/HipCrushProc.cpp
    libs/airwindows_limited/plugins/kWoodRoom.cpp
    libs/airwindows_limited/plugins/kWoodRoomProc.cpp
    libs/airwindows_limited/plugins/RingModulator.cpp
    libs/airwindows_limited/plugins/RingModulatorProc.cpp
    libs/airwindows_limited/plugins/PrimeFIR.cpp
    libs/airwindows_limited/plugins/PrimeFIRProc.cpp
    libs/airwindows_limited/plugins/Hypersoft.cpp
    libs/airwindows_limited/plugins/HypersoftProc.cpp
    libs/airwindows_limited/plugins/DeRez3.cpp
    libs/airwindows_limited/plugins/DeRez3Proc.cpp
    libs/airwindows_limited/plugins/CrunchCoat.cpp
    libs/airwindows_limited/plugins/CrunchCoatProc.cpp
    # libs/airwindows_limited/plugins/Galactic3Ambisonic.cpp
    # libs/airwindows_limited/plugins/Galactic3AmbisonicProc.cpp
    libs/airwindows_limited/plugins/BitGlitter.cpp
    libs/airwindows_limited/plugins/BitGlitterProc.cpp
    libs/airwindows_limited/plugins/ToTape9.cpp
    libs/airwindows_limited/plugins/ToTape9Proc.cpp
    libs/airwindows_limited/plugins/Donut.cpp
    libs/airwindows_limited/plugins/DonutProc.cpp
    libs/airwindows_limited/plugins/GlitchShifter.cpp
    libs/airwindows_limited/plugins/GlitchShifterProc.cpp
    libs/airwindows_limited/plugins/WoodenBoxProc.cpp
    libs/airwindows_limited/plugins/WoodenBox.cpp
    libs/airwindows_limited/plugins/PitchNasty.cpp
    libs/airwindows_limited/plugins/PitchNastyProc.cpp
    libs/airwindows_limited/plugins/WoodenChest.cpp
    libs/airwindows_limited/plugins/WoodenChestProc.cpp
)

target_compile_definitions(AWLIMITED PUBLIC _USE_MATH_DEFINES=1)
target_compile_options(AWLIMITED PRIVATE -w)

add_executable(NephosCLI
    src/granularsynth.cpp
    src/nephosmain.cpp
    src/easing.cpp
    src/grainfx.cpp
    src/octoshifter/modcurves.cpp
)

juce_add_console_app(SpectralTesting
    PRODUCT_NAME "Console App Example"
) 

target_sources(SpectralTesting
    PRIVATE
        src/spectral/main.cpp
        src/spectral/vcv_wavetable/pffft.c
        )
    
target_compile_definitions(SpectralTesting
PRIVATE
    NOJUCE=0
    # JUCE_WEB_BROWSER and JUCE_USE_CURL would be on by default, but you might not need them.
    JUCE_WEB_BROWSER=0  # If you remove this, add `NEEDS_WEB_BROWSER TRUE` to the `juce_add_console_app` call
    _USE_MATH_DEFINES=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_USE_CURL=0)    # If you remove this, add `NEEDS_CURL TRUE` to the `juce_add_console_app` call
    
target_compile_options(SpectralTesting PRIVATE -mavx2 -mfma -Rpass=loop-vectorize
            -Rpass-missed=loop-vectorize)

target_link_libraries(SpectralTesting
    PRIVATE
        # ConsoleAppData            # If you'd created a binary data target, you'd link to it here
        juce::juce_core
        juce::juce_audio_utils
        juce::juce_dsp
        fmt
        libs/libpng/libpng18_static
    PUBLIC
        # juce::juce_recommended_config_flags
        # juce::juce_recommended_warning_flags)
)    

juce_add_plugin(NephosPlugin
    VERSION 0.1                               # Set this if the plugin version is different to the project version
    ICON_BIG Assets/tgicon01.png                              # ICON_* arguments specify a path to an image file to use as an icon for the Standalone
    # ICON_SMALL ...
    COMPANY_NAME "Xenakios"                          # Specify the name of the plugin's author
    # IS_SYNTH TRUE/FALSE                       # Is this a synth or an effect?
    NEEDS_MIDI_INPUT TRUE               # Does the plugin need midi input?
    NEEDS_MIDI_OUTPUT FALSE              # Does the plugin need midi output?
    # IS_MIDI_EFFECT TRUE/FALSE                 # Is this plugin a MIDI effect?
    # EDITOR_WANTS_KEYBOARD_FOCUS TRUE/FALSE    # Does the editor need keyboard focus?
    COPY_PLUGIN_AFTER_BUILD TRUE        # Should the plugin be installed to a default location after building?
    PLUGIN_MANUFACTURER_CODE Xenk               # A four-character manufacturer id with at least one upper-case character
    PLUGIN_CODE 68ae                            # A unique four-character plugin id with exactly one upper-case character
                                                # GarageBand 10.3 requires the first letter to be upper-case, and the remaining letters to be lower-case
    FORMATS AU VST3 Standalone                  # The formats to build. Other valid formats are: AAX Unity VST AU AUv3
    PRODUCT_NAME "Nephos")        # The name of the final executable, which can differ from the target name

# juce_generate_juce_header(AudioPluginExample)

target_sources(NephosPlugin
    PRIVATE
        src/granularsynth.cpp
        src/juceplugin/PluginProcessor.cpp
        src/juceplugin/PluginEditor.cpp
        src/juceplugin/dashboardcomponent.cpp
        src/grainfx.cpp
        src/js_impl.cpp
        src/easing.cpp
        src/octoshifter/modcurves.cpp
        src/juceplugin/xap_slider.cpp
        src/juceplugin/modulecomponents.cpp
        src/juceplugin/audiovisualizercomponent.cpp
        src/juceplugin/lfocomponent.cpp
        src/juceplugin/dropdowncomponent.cpp
)   

# target_compile_options(NephosPlugin PRIVATE -mavx2 -mfma -Rpass=loop-vectorize -Rpass-missed=loop-vectorize -Werror=return-type "$<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>")
target_compile_definitions(NephosPlugin
    PUBLIC
        # JUCE_WEB_BROWSER and JUCE_USE_CURL would be on by default, but you might not need them.
        JUCE_WEB_BROWSER=0  # If you remove this, add `NEEDS_WEB_BROWSER TRUE` to the `juce_add_plugin` call
        JUCE_USE_CURL=0     # If you remove this, add `NEEDS_CURL TRUE` to the `juce_add_plugin` call
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_ASIO=1
        _USE_MATH_DEFINES=1
        )

target_link_libraries(NephosPlugin
    PRIVATE
        # AudioPluginData           # If we'd created a binary data target, we'd link to it here
        juce::juce_audio_utils
        juce::juce_dsp
        fmt
        AWLIMITED
        SQLITE
    PUBLIC
        juce::juce_recommended_config_flags
        # juce::juce_recommended_lto_flags
        # juce::juce_recommended_warning_flags
        )

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # target_compile_options(ToneGranulatorPlugin INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus;/Zc:char8_t->")
elseif(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    # target_compile_options(ToneGranulatorPlugin INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>")
endif()


target_compile_definitions(NephosCLI PUBLIC _USE_MATH_DEFINES=1)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    set(X86_COMPILE_OPTIONS
        -mavx2
        -mfma
        -Werror=return-type
        $<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>
    )

    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        list(APPEND X86_COMPILE_OPTIONS
            -Rpass=loop-vectorize
            -Rpass-missed=loop-vectorize
        )
    endif()
    

    target_compile_options(NephosCLI PRIVATE ${X86_COMPILE_OPTIONS})
    target_compile_options(AWLIMITED PRIVATE ${X86_COMPILE_OPTIONS})
    target_compile_options(NephosPlugin PRIVATE ${X86_COMPILE_OPTIONS})
    
    if(WIN32)
        # Clang on Windows — links against MSVC runtime, not libc++
        # target_link_options(NephosCLI PRIVATE -fuse-ld=lld)
        # target_link_options(AWLIMITED PRIVATE -fuse-ld=lld)
        # target_link_options(NephosPlugin PRIVATE -fuse-ld=lld)
    elseif(APPLE)
        # Intel Mac — libc++ and clang already defaults, nothing extra needed
        message(STATUS "x86_64 macOS (Intel Mac) build")
    else()
        # Linux x86_64 — add any Linux-specific flags here if needed
    endif()

    message(STATUS "x86_64 build (${CMAKE_SYSTEM_NAME})")

elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    set(ARM64_COMPILE_OPTIONS
        -march=armv8-a+simd
        -Werror=return-type
        $<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>
    )
    set(ARM64_LINK_OPTIONS)

    if(APPLE)
        # Apple Silicon — libc++ and clang are already defaults
        list(APPEND ARM64_COMPILE_OPTIONS -mcpu=apple-m1)
        message(STATUS "ARM64 macOS (Apple Silicon) build")
    elseif(UNIX)
        # Linux ARM64 (e.g. Raspberry Pi)
        # list(APPEND ARM64_COMPILE_OPTIONS -stdlib=libc++)
        # list(APPEND ARM64_LINK_OPTIONS -stdlib=libc++ -fuse-ld=lld-20)
        message(STATUS "ARM64 Linux build")
    endif()

    target_compile_options(NephosCLI PRIVATE ${ARM64_COMPILE_OPTIONS})
    target_compile_options(AWLIMITED PRIVATE ${ARM64_COMPILE_OPTIONS})
    target_compile_options(NephosPlugin PRIVATE ${ARM64_COMPILE_OPTIONS})
    target_link_options(NephosCLI    PRIVATE ${ARM64_LINK_OPTIONS})
    target_link_options(AWLIMITED    PRIVATE ${ARM64_LINK_OPTIONS})
    target_link_options(NephosPlugin    PRIVATE ${ARM64_LINK_OPTIONS})
    message(STATUS "ARM64 build (${CMAKE_SYSTEM_NAME})")

elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm")
    message(WARNING "ARM 32-bit detected — this is not a supported configuration")

endif()


target_link_libraries(NephosCLI PRIVATE AWLIMITED fmt::fmt)

juce_add_plugin(OctoShifter
    VERSION 0.1                               # Set this if the plugin version is different to the project version
    ICON_BIG Assets/tgicon01.png                              # ICON_* arguments specify a path to an image file to use as an icon for the Standalone
    # ICON_SMALL ...
    COMPANY_NAME "Xenakios"                          # Specify the name of the plugin's author
    # IS_SYNTH TRUE/FALSE                       # Is this a synth or an effect?
    NEEDS_MIDI_INPUT TRUE               # Does the plugin need midi input?
    NEEDS_MIDI_OUTPUT FALSE              # Does the plugin need midi output?
    # IS_MIDI_EFFECT TRUE/FALSE                 # Is this plugin a MIDI effect?
    # EDITOR_WANTS_KEYBOARD_FOCUS TRUE/FALSE    # Does the editor need keyboard focus?
    COPY_PLUGIN_AFTER_BUILD TRUE        # Should the plugin be installed to a default location after building?
    PLUGIN_MANUFACTURER_CODE Xenk               # A four-character manufacturer id with at least one upper-case character
    PLUGIN_CODE 68af                            # A unique four-character plugin id with exactly one upper-case character
                                                # GarageBand 10.3 requires the first letter to be upper-case, and the remaining letters to be lower-case
    FORMATS AU VST3 Standalone                  # The formats to build. Other valid formats are: AAX Unity VST AU AUv3
    PRODUCT_NAME "OctoShifter")        # The name of the final executable, which can differ from the target name

# juce_generate_juce_header(AudioPluginExample)

target_sources(OctoShifter
    PRIVATE
        src/octoshifter/PluginProcessor.cpp
        src/octoshifter/PluginEditor.cpp
        src/juceplugin/xap_slider.cpp
        src/juceplugin/dropdowncomponent.cpp
        src/octoshifter/modcurves.cpp
)   

# target_compile_options(NephosPlugin PRIVATE -mavx2 -mfma -Rpass=loop-vectorize -Rpass-missed=loop-vectorize -Werror=return-type "$<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>")
target_compile_definitions(OctoShifter
    PUBLIC
        # JUCE_WEB_BROWSER and JUCE_USE_CURL would be on by default, but you might not need them.
        JUCE_WEB_BROWSER=0  # If you remove this, add `NEEDS_WEB_BROWSER TRUE` to the `juce_add_plugin` call
        JUCE_USE_CURL=0     # If you remove this, add `NEEDS_CURL TRUE` to the `juce_add_plugin` call
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_ASIO=1
        _USE_MATH_DEFINES=1
        )

target_compile_options(OctoShifter PRIVATE
        -mavx2
        -mfma
        -Werror=return-type
        $<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>
    )

target_link_libraries(OctoShifter
    PRIVATE
        # AudioPluginData           # If we'd created a binary data target, we'd link to it here
        juce::juce_audio_utils
        juce::juce_dsp
        fmt
        
        
    PUBLIC
        juce::juce_recommended_config_flags
        # juce::juce_recommended_lto_flags
        # juce::juce_recommended_warning_flags
        )
