cmake_minimum_required(VERSION 3.22)
project(SoundFrankOne VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
# libreria runtime inclusa nell'exe: non serve installare altro
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# JUCE: usa -DJUCE_DIR=percorso oppure viene scaricato automaticamente
if(JUCE_DIR AND EXISTS "${JUCE_DIR}/CMakeLists.txt")
  add_subdirectory(${JUCE_DIR} juce)
else()
  include(FetchContent)
  FetchContent_Declare(juce GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 9.0.7 GIT_SHALLOW ON)
  FetchContent_MakeAvailable(juce)
endif()

# Opzionale: chi possiede il vecchio SDK VST2 di Steinberg puo' abilitare i plugin VST2
set(VST2_SDK_DIR "" CACHE PATH "Cartella del VST2 SDK (opzionale)")
# Opzionale: ASIO per bassa latenza su Windows
option(SF1_ASIO "Abilita il driver ASIO" ON)

juce_add_gui_app(SoundFrankOne PRODUCT_NAME "Sound Frank One" COMPANY_NAME "Sound Frank"
                 VERSION ${PROJECT_VERSION})
target_sources(SoundFrankOne PRIVATE Source/Main.cpp)
target_compile_definitions(SoundFrankOne PRIVATE
  JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_LV2=1 JUCE_PLUGINHOST_AU=1
  JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=0
  JUCE_APPLICATION_NAME_STRING="Sound Frank One" JUCE_APPLICATION_VERSION_STRING="${PROJECT_VERSION}")
if(WIN32 AND SF1_ASIO)
  target_compile_definitions(SoundFrankOne PRIVATE JUCE_ASIO=1)
endif()
if(VST2_SDK_DIR)
  target_include_directories(SoundFrankOne PRIVATE ${VST2_SDK_DIR})
  target_compile_definitions(SoundFrankOne PRIVATE JUCE_PLUGINHOST_VST=1)
endif()
target_link_libraries(SoundFrankOne PRIVATE
  juce::juce_audio_utils juce::juce_audio_processors juce::juce_gui_extra
  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# Piccolo sintetizzatore VST3 usato per collaudare l'hosting (-DSF1_TESTS=ON)
option(SF1_TESTS "Compila il plugin di prova" OFF)
if(SF1_TESTS)
  juce_add_plugin(SF1TestSynth PRODUCT_NAME "SF1 Test Synth" FORMATS VST3 IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE PLUGIN_MANUFACTURER_CODE Sfr1 PLUGIN_CODE Tsyn)
  target_sources(SF1TestSynth PRIVATE tests/TestSynth.cpp)
  target_compile_definitions(SF1TestSynth PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
  target_link_libraries(SF1TestSynth PRIVATE juce::juce_audio_utils)
endif()
