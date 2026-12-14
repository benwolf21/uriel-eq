cmake_minimum_required(VERSION 3.22)
set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "")
project(Uriel VERSION 1.0.0)
set(CMAKE_CXX_STANDARD 20)
set(JUCE_PATH "$ENV{HOME}/Developer/JUCE" CACHE PATH "Path to a JUCE checkout")
add_subdirectory(${JUCE_PATH} ${CMAKE_BINARY_DIR}/JUCE EXCLUDE_FROM_ALL)

juce_add_plugin(Uriel
    COMPANY_NAME "Wolf"
    PRODUCT_NAME "Uriel"
    BUNDLE_ID "com.wolfaudio.uriel"
    PLUGIN_MANUFACTURER_CODE Wolf
    PLUGIN_CODE Urel
    FORMATS AU VST3 Standalone
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(Uriel PRIVATE Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(Uriel PRIVATE Source Source/DSP Source/UI)
target_compile_definitions(Uriel PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(Uriel PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

juce_add_console_app(UrielSnapshot PRODUCT_NAME "UrielSnapshot")
target_sources(UrielSnapshot PRIVATE Tools/UrielSnapshot.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(UrielSnapshot PRIVATE Source Source/DSP Source/UI)
target_compile_definitions(UrielSnapshot PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_Name="Uriel" JucePlugin_Build_Standalone=0)
target_link_libraries(UrielSnapshot PRIVATE juce::juce_audio_utils juce::juce_dsp juce::juce_audio_formats PUBLIC juce::juce_recommended_config_flags)

juce_add_console_app(UrielBandTests PRODUCT_NAME "UrielBandTests")
target_sources(UrielBandTests PRIVATE Tools/UrielBandTests.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp)
target_include_directories(UrielBandTests PRIVATE Source Source/DSP Source/UI)
target_compile_definitions(UrielBandTests PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_Name="Uriel" JucePlugin_Build_Standalone=0)
target_link_libraries(UrielBandTests PRIVATE juce::juce_audio_utils juce::juce_dsp PUBLIC juce::juce_recommended_config_flags)
