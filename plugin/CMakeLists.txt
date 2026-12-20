cmake_minimum_required(VERSION 3.22)
project(Qualia VERSION 0.4.0 LANGUAGES C CXX OBJC OBJCXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Oldest macOS")

# JUCE lives outside the repository (see plugin/README.md).
set(JUCE_DIR_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../toolchain/juce/JUCE" CACHE PATH "JUCE folder")
add_subdirectory("${JUCE_DIR_PATH}" JUCE EXCLUDE_FROM_ALL)

juce_add_plugin(Qualia
  PRODUCT_NAME "Qualia"
  COMPANY_NAME "Qualia"
  BUNDLE_ID "local.qualia.plugin"
  PLUGIN_MANUFACTURER_CODE Qual
  PLUGIN_CODE Qmix
  FORMATS AU
  AU_MAIN_TYPE kAudioUnitType_Effect
  COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(Qualia PRIVATE Source/Plugin.cpp Source/Dictation.mm)
target_include_directories(Qualia PRIVATE Source)
target_compile_definitions(Qualia PUBLIC
  JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
juce_add_binary_data(QualiaResources SOURCES Resources/wordmark.png)
target_link_libraries(Qualia
  PRIVATE juce::juce_audio_utils QualiaResources
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# Plain C++ checks for the measurement and capture code; no JUCE needed.
add_executable(spike_check tests/spike_check.cpp)
target_include_directories(spike_check PRIVATE Source)
add_executable(processor_check tests/processor_check.cpp)
target_include_directories(processor_check PRIVATE Source)
target_compile_options(processor_check PRIVATE -O2)
add_executable(analysis_check tests/analysis_check.cpp)
target_include_directories(analysis_check PRIVATE Source)
target_compile_options(analysis_check PRIVATE -O2)
