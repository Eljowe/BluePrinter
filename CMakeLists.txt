cmake_minimum_required(VERSION 3.22)

project(BluePrinter VERSION 1.4.0)

# CMake 4.x normalizes install() DESTINATION paths; with this policy set,
# backslashes in -DBLUEPRINTER_VST3_DIR="C:\Users\...\VST3" are treated as
# literal path separators instead of invalid escapes ("\U" errors).
if(POLICY CMP0177)
    cmake_policy(SET CMP0177 NEW)
endif()

set(JUCE_DIR "C:/JUCE/JUCE" CACHE PATH "Path to the JUCE source tree")

add_subdirectory(${JUCE_DIR} JUCE EXCLUDE_FROM_ALL)

# Cross-platform formats (ADR-0006): AU is macOS-only; VST3 + Standalone
# everywhere. The WebView2 SDK is Windows-only — other platforms use WKWebView
# (macOS) / WebKitGTK (Linux), which JUCE pulls from the platform SDK.
set(BLUEPRINTER_FORMATS VST3 Standalone)
if(APPLE)
    list(APPEND BLUEPRINTER_FORMATS AU)
endif()

set(BLUEPRINTER_NEEDS_WEBVIEW2 FALSE)
if(WIN32)
    set(BLUEPRINTER_NEEDS_WEBVIEW2 TRUE)
endif()

juce_add_plugin(BluePrinter
    COMPANY_NAME "Retrokielto"
    PRODUCT_NAME "BluePrinter"
    BUNDLE_ID "com.retrokielto.BluePrinter"
    PLUGIN_MANUFACTURER_CODE Rtrk
    PLUGIN_CODE BlPt
    FORMATS ${BLUEPRINTER_FORMATS}
    # Enables juce::WebBrowserComponent and (on Linux) links WebKitGTK + GTK.
    NEEDS_WEB_BROWSER TRUE
    # Windows-only: links the WebView2 loader; other platforms use WKWebView /
    # WebKitGTK from the platform SDK.
    NEEDS_WEBVIEW2 ${BLUEPRINTER_NEEDS_WEBVIEW2}
    COPY_PLUGIN_AFTER_BUILD FALSE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT TRUE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/Source/icon.svg")

juce_generate_juce_header(BluePrinter)

target_sources(BluePrinter PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginProcessor_Live.cpp
    Source/PluginProcessor_Jam.cpp
    Source/PluginProcessor_Song.cpp
    Source/PluginProcessor_Library.cpp
    Source/PluginEditor.cpp
    Source/WebViewEditor.cpp
    Source/WebViewEditor_Dialogs.cpp
    Source/WebViewEditor_Plugins.cpp
    Source/SnippetLibrary.cpp
    Source/PluginChain.cpp
    Source/Vst3Library.cpp
    Source/KeyDetector.cpp
    Source/MelodyAnalyzer.cpp
    Source/MelodyPlayer.cpp
    Source/LooperGridMath.cpp
    Source/ChainStateMigration.cpp
    Source/ChainPreset.cpp
    Source/ClickSynth.cpp
    Source/MetronomePlayer.cpp
    Source/MidiClockOutput.cpp
    Source/TakeRecorder.cpp
    Source/Looper.cpp
    Source/Resampler.cpp
    Source/RestoreSelfHeal.cpp
    Source/StemCapture.cpp
    Source/SetlistStore.cpp
    Source/SongStore.cpp
    Source/SongAudioStore.cpp
    Source/ChainStatePersistence.cpp
    Source/MidiControllerMap.cpp
    Source/LiveRig.cpp
    Source/StepSequencer.cpp
    Source/MultiTrackLooper.cpp)

target_include_directories(BluePrinter PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR})

target_compile_definitions(BluePrinter PRIVATE
    JUCE_USE_CURL=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_IGNORE_VST3_MISMATCHED_PARAMETER_ID_WARNING=1
    JUCE_ENABLE_DBG_OUTPUT=$<IF:$<CONFIG:Debug>,1,0>)

# The WebView2 backend definition only makes sense on Windows.
# JUCE_ASIO enables the ASIO audio backend (Windows-only) so ASIO drivers
# such as FlexASIO and interfaces' native ASIO drivers show up in the
# standalone's Audio/MIDI Settings. JUCE 8 bundles the ASIO headers, so no
# Steinberg SDK download is needed — but the resulting binary depends on
# those headers and must follow Steinberg's ASIO license terms.
if(WIN32)
    target_compile_definitions(BluePrinter PRIVATE
        JUCE_USE_WIN_WEBVIEW2=1
        JUCE_ASIO=1)
endif()

if(APPLE)
    target_compile_definitions(BluePrinter PRIVATE JUCE_PLUGINHOST_AU=1)
endif()

# Custom standalone app shell (Source/StandaloneApp.cpp): unlocks 32-in/32-out
# hardware channels in the Audio/MIDI Settings dialog and lock-free
# per-MIDI-device routing, which stock JUCE caps at the default 7.1 bus and
# merges into one stream. Standalone target only — the VST3/AU wrappers keep
# the stock entry point and never see the custom-app define.
if(TARGET BluePrinter_Standalone)
    target_compile_definitions(BluePrinter_Standalone PRIVATE JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
    target_sources(BluePrinter_Standalone PRIVATE Source/StandaloneApp.cpp)
endif()

target_link_libraries(BluePrinter PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_plugin_client
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_core
    juce::juce_data_structures
    juce::juce_dsp
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra)

# Emit PDBs in Release builds too. The crash handler writes backtraces as
# module+offset (see setCrashOp / bluePrinterCrashHandler); without a PDB
# only dumpbin could chase those offsets. With /Zi + /DEBUG the offset can
# be mapped straight back to a function (scripts/symbolize-crash.ps1 or the
# .map below).
if(MSVC)
    foreach(tgt BluePrinter BluePrinter_Standalone BluePrinter_VST3)
        if(TARGET ${tgt})
            target_compile_options(${tgt} PRIVATE $<$<CONFIG:Release>:/Zi>)
            target_link_options(${tgt} PRIVATE $<$<CONFIG:Release>:/DEBUG>)
        endif()
    endforeach()

    # A linker /MAP file as well: plain-text symbol table (every public
    # symbol + its RVA), greppable without WinDbg/DIA. `dumpbin /headers`
    # gives the image base; a crash-info.txt "module + 0x..." offset maps
    # to the nearest function by scanning the map's executable-section
    # entries. The map lands next to the exe as BluePrinter.map.
    target_link_options(BluePrinter_Standalone PRIVATE
        $<$<CONFIG:Release>:/MAP:${CMAKE_CURRENT_BINARY_DIR}/BluePrinter_artefacts/Release/Standalone/BluePrinter.map>)
endif()

# ==============================================================================
# Install rules
#
# After building, run from an *elevated* PowerShell so the install can write
# to Program Files:
#
#   cmake --build build --config Release --target INSTALL
#   # or equivalently:
#   cmake --install build --config Release
#
# By default the standalone goes to C:\Program Files\BluePrinter\BluePrinter.exe
# and the VST3 to C:\Program Files\Common Files\VST3\BluePrinter.vst3 (so any
# DAW that scans the standard VST3 folder picks it up). A Start Menu
# shortcut named "BluePrinter" is created in the *per-user* Start Menu
# folder so Windows search finds it — that one doesn't need admin.
#
# To install without admin, point CMAKE_INSTALL_PREFIX at a user folder:
#   cmake --install build --config Release --prefix C:\Users\<you>\BluePrinter
# Then add the VST3 location to your DAW's scan paths.
# ==============================================================================
if(WIN32)
    # Where the VST3 bundle ends up. DAWs scan this folder by default.
    # Override with -DBLUEPRINTER_VST3_DIR="..." if you keep your VST3s
    # somewhere non-standard.
    if(NOT DEFINED BLUEPRINTER_VST3_DIR)
        set(BLUEPRINTER_VST3_DIR "C:/Program Files/Common Files/VST3")
    endif()

    # Standalone .exe → <prefix>/BluePrinter.exe
    install(PROGRAMS $<TARGET_FILE:BluePrinter_Standalone>
        DESTINATION .
        RENAME BluePrinter.exe)

    # VST3 bundle → <BLUEPRINTER_VST3_DIR>/BluePrinter.vst3
    # Note: $<TARGET_FILE:BluePrinter_VST3> points at the inner .vst3
    # DLL inside the bundle, not at the bundle directory itself. JUCE
    # emits the bundle at <bin>/BluePrinter_artefacts/<Config>/VST3/,
    # so we go through $<CONFIG> to pick the right one at install time.
    install(DIRECTORY
        "${CMAKE_BINARY_DIR}/BluePrinter_artefacts/$<CONFIG>/VST3/BluePrinter.vst3"
        DESTINATION "${BLUEPRINTER_VST3_DIR}")

    # Start Menu shortcut so Windows search picks up "BluePrinter".
    # install(SCRIPT) runs the .cmake at install time on the host.
    install(SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install-shortcut.cmake")

    # Ship the WebUI build output next to the standalone so the running
    # app can find WebUI/dist/index.html. findLocalWebUiDistIndex() in
    # WebViewEditor.cpp walks up from the executable looking for this
    # directory. Skip silently if it doesn't exist (e.g. a build done
    # without running `npm install && npm run build` first).
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/WebUI/dist"
        DESTINATION WebUI
        OPTIONAL)

    # Embed the WebUI into the VST3 bundle at build time
    # (Contents/Resources/WebUI/dist — copy_directory copies the *contents*
    # of the source dir, so the destination must include the dist level) so
    # the editor can always find it, regardless of which process hosts the
    # plugin. A build-time copy (not an install rule) so any install that
    # copies the bundle straight from the build tree carries the UI too.
    add_custom_command(TARGET BluePrinter_VST3 POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/WebUI/dist
            -DDST=$<TARGET_FILE_DIR:BluePrinter_VST3>/../../Contents/Resources/WebUI/dist
            -DCONFIG=$<CONFIG>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy-webui.cmake"
        COMMENT "Embedding WebUI into VST3 bundle")
endif()

# Make the built artefacts self-contained on every platform (0044/0045):
# `findLocalWebUiDistIndex()` walks up from the executable and accepts either
# `<dir>/WebUI/dist` or `<dir>/Contents/Resources/WebUI/dist`, so copy the
# WebUI next to the standalone and into each plugin bundle's Resources. The
# Windows VST3 embed lives in the `if(WIN32)` block above; this covers the
# non-Windows VST3 and the macOS AU.
add_custom_command(TARGET BluePrinter_Standalone POST_BUILD
    COMMAND ${CMAKE_COMMAND}
        -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/WebUI/dist
        -DDST=$<TARGET_FILE_DIR:BluePrinter_Standalone>/WebUI/dist
        -DCONFIG=$<CONFIG>
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy-webui.cmake"
    COMMENT "Copying WebUI next to the standalone")

if(NOT WIN32)
    add_custom_command(TARGET BluePrinter_VST3 POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/WebUI/dist
            -DDST=$<TARGET_FILE_DIR:BluePrinter_VST3>/../../Contents/Resources/WebUI/dist
            -DCONFIG=$<CONFIG>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy-webui.cmake"
        COMMENT "Embedding WebUI into VST3 bundle")
endif()

if(APPLE)
    add_custom_command(TARGET BluePrinter_AU POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/WebUI/dist
            -DDST=$<TARGET_FILE_DIR:BluePrinter_AU>/../../Contents/Resources/WebUI/dist
            -DCONFIG=$<CONFIG>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy-webui.cmake"
        COMMENT "Embedding WebUI into AU bundle")
endif()

# ==============================================================================
# Tests
#
# Pure-logic unit tests: no audio device, no plugin instantiation, no
# WebView2. Configure with -DBUILD_TESTING=ON (the default), then:
#
#   cmake --build build --target BluePrinterTests
#   ctest --test-dir build --output-on-failure
#
# CI configures with BUILD_TESTING=ON (see .github/workflows/build.yml).
# ==============================================================================
include(CTest)

if(BUILD_TESTING)
    juce_add_console_app(BluePrinterTests PRODUCT_NAME "BluePrinter Tests")

    target_sources(BluePrinterTests PRIVATE
        Tests/TestRunner.cpp
        Tests/test_KeyDetector.cpp
        Tests/test_SnippetLibrary.cpp
        Tests/test_LooperGridMath.cpp
        Tests/test_ChainStateMigration.cpp
        Tests/test_MidiChannelFilter.cpp
        Tests/test_ClickSynth.cpp
        Tests/test_MetronomePlayer.cpp
        Tests/test_MidiClockMath.cpp
        Tests/test_MidiSendQueue.cpp
        Tests/test_SoftClip.cpp
        Tests/test_MeterMath.cpp
        Tests/test_ChainCpuMath.cpp
        Tests/test_DelayCompensation.cpp
        Tests/test_DelayLine.cpp
        Tests/test_Meter.cpp
        Tests/test_LoopPlayback.cpp
        Tests/test_ChainRouting.cpp
        Tests/test_CaptureWrite.cpp
        Tests/test_CaptureCopy.cpp
        Tests/test_PreRollMath.cpp
        Tests/test_Tuner.cpp
        Tests/test_MelodyAnalyzer.cpp
        Tests/test_MelodyPlayer.cpp
        Tests/test_ChainPreset.cpp
        Tests/test_TakeRecorder.cpp
        Tests/test_Looper.cpp
        Tests/test_Resampler.cpp
        Tests/test_TapTempo.cpp
        Tests/test_RestoreSelfHeal.cpp
        Tests/test_StemCapture.cpp
        Tests/test_SetlistStore.cpp
        Tests/test_SongStore.cpp
        Tests/test_SongCapture.cpp
        Tests/test_SongAudioStore.cpp
        Tests/test_EditorWindowMath.cpp
        Tests/test_MidiControllerMap.cpp
        Tests/test_LiveRig.cpp
        Tests/test_StepSequencer.cpp
        Tests/test_MultiTrackLooper.cpp
        # Production sources under test. Kept deliberately minimal so the
        # test target never pulls in WebView2, the plugin host, or the
        # audio device layer.
        Source/KeyDetector.cpp
        Source/MelodyAnalyzer.cpp
        Source/MelodyPlayer.cpp
        Source/SnippetLibrary.cpp
        Source/LooperGridMath.cpp
        Source/ChainStateMigration.cpp
        Source/ChainPreset.cpp
        Source/ClickSynth.cpp
        Source/MetronomePlayer.cpp
        Source/TakeRecorder.cpp
        Source/Looper.cpp
        Source/Resampler.cpp
        Source/SongAudioStore.cpp
        Source/RestoreSelfHeal.cpp
        Source/StemCapture.cpp
        Source/SetlistStore.cpp
        Source/SongStore.cpp
        Source/MidiControllerMap.cpp
        Source/LiveRig.cpp
        Source/StepSequencer.cpp
        Source/MultiTrackLooper.cpp)

    juce_generate_juce_header(BluePrinterTests)

    target_include_directories(BluePrinterTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Source)

    target_link_libraries(BluePrinterTests PRIVATE
        juce::juce_dsp
        juce::juce_audio_formats
        juce::juce_data_structures
        juce::juce_core)

    add_test(NAME BluePrinterTests COMMAND BluePrinterTests)

    # Bridge event-name parity (ticket 0013): kept as a Node script so it
    # can import bridge.js and compare its maps against WebViewEditor.h.
    # Requires node, which CI already has (setup-node before configure).
    find_program(BLUEPRINTER_NODE_EXECUTABLE NAMES node)

    if(BLUEPRINTER_NODE_EXECUTABLE)
        add_test(NAME BridgeEventParity
                 COMMAND ${BLUEPRINTER_NODE_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/Tests/check-bridge-events.mjs)

        # Practice-scale theory (0053): the helpers are pure JS in
        # WebUI/src/utils.js, so the regression check imports them directly.
        add_test(NAME ScaleTheory
                 COMMAND ${BLUEPRINTER_NODE_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/Tests/check-scale-theory.mjs)

        # Songwriting chord theory (0058): pure JS in WebUI/src/chords.js.
        add_test(NAME ChordTheory
                 COMMAND ${BLUEPRINTER_NODE_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/Tests/check-chord-theory.mjs)

        # Song-builder model (0065): pure JS in WebUI/src/songModel.js.
        add_test(NAME SongModel
                 COMMAND ${BLUEPRINTER_NODE_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/Tests/check-song-model.mjs)
    else()
        message(STATUS "node not found: BridgeEventParity test disabled")
    endif()
endif()

