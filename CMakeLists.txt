cmake_minimum_required(VERSION 3.22)
project(Rvstudios VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(RV_FORMATS AUv3 Standalone)
else()
  set(RV_FORMATS AU VST3 Standalone)
endif()
juce_add_plugin(Rvstudios
  PRODUCT_NAME "Rvstudios" COMPANY_NAME "Rvstudios"
  BUNDLE_ID com.rvstudios.vocal
  PLUGIN_MANUFACTURER_CODE Rvst PLUGIN_CODE Rvv1
  FORMATS ${RV_FORMATS}
  MICROPHONE_PERMISSION_ENABLED TRUE
  MICROPHONE_PERMISSION_TEXT "Needed to hear your voice")
target_sources(Rvstudios PRIVATE Source/Plugin.cpp)
target_compile_definitions(Rvstudios PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
  JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_USE_MP3AUDIOFORMAT=1)
target_link_libraries(Rvstudios PRIVATE juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags)
