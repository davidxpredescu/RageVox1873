cmake_minimum_required(VERSION 3.22)
project(RageVox VERSION 1.0.0)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.8 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(RageVox PRODUCT_NAME "RageVox" PLUGIN_MANUFACTURER_CODE Rgvx PLUGIN_CODE Rvx1
    FORMATS VST3)
target_sources(RageVox PRIVATE Source/Plugin.cpp)
target_compile_definitions(RageVox PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(RageVox PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags)
