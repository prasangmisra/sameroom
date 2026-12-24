cmake_minimum_required(VERSION 3.22)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "")
project(SameRoom VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE GIT_TAG 8.0.10 GIT_SHALLOW ON)
set(NO_TESTS ON CACHE BOOL "" FORCE)
# The patch keeps trying to connect while a person is still pasting the reply code.
FetchContent_Declare(libjuice GIT_REPOSITORY https://github.com/paullouisageneau/libjuice GIT_TAG v1.7.6 GIT_SHALLOW ON
    PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/net/patch-libjuice.cmake)
FetchContent_Declare(monocypher GIT_REPOSITORY https://github.com/LoupVaillant/Monocypher GIT_TAG 4.0.2 GIT_SHALLOW ON)
FetchContent_MakeAvailable(JUCE libjuice monocypher)

add_library(sameroom_core STATIC core/Engine.cpp net/PeerLink.cpp net/ShortCode.cpp ${monocypher_SOURCE_DIR}/src/monocypher.c)
target_include_directories(sameroom_core PUBLIC core net PRIVATE ${monocypher_SOURCE_DIR}/src)
target_link_libraries(sameroom_core PUBLIC LibJuice::LibJuiceStatic)
set_target_properties(sameroom_core juice-static PROPERTIES POSITION_INDEPENDENT_CODE ON)

option(SAMEROOM_INSTALL "Install the AU after building" OFF)
set(FORMATS Standalone)
if(APPLE)
    set(FORMATS AU Standalone)
endif()
set(SAMEROOM_SERVICE "" CACHE STRING "Address of the short code service")
juce_add_plugin(SameRoom
    COMPANY_NAME "SameRoom"
    BUNDLE_ID com.sameroom.plugin
    PLUGIN_MANUFACTURER_CODE Smrm
    PLUGIN_CODE Smr1
    FORMATS ${FORMATS}
    PRODUCT_NAME "SameRoom"
    AU_MAIN_TYPE kAudioUnitType_Effect
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "SameRoom sends your voice to the producer."
    COPY_PLUGIN_AFTER_BUILD ${SAMEROOM_INSTALL})
target_sources(SameRoom PRIVATE plugin/Processor.cpp plugin/Editor.cpp)
target_compile_definitions(SameRoom PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_DISPLAY_SPLASH_SCREEN=0 SAMEROOM_SERVICE="${SAMEROOM_SERVICE}" SAMEROOM_VERSION="${PROJECT_VERSION}")
target_link_libraries(SameRoom
    PRIVATE sameroom_core juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)

enable_testing()
add_executable(sim tests/sim.cpp)
target_link_libraries(sim PRIVATE sameroom_core)
foreach(part distance wifi city live record takes singer bounce)
    add_test(NAME sim-${part} COMMAND sim ${part})
endforeach()
juce_add_console_app(endtoend PRODUCT_NAME "endtoend")
target_sources(endtoend PRIVATE tests/endtoend.cpp plugin/Processor.cpp plugin/Editor.cpp)
target_compile_definitions(endtoend PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_Name="SameRoom" SAMEROOM_VERSION="${PROJECT_VERSION}")
target_link_libraries(endtoend PRIVATE sameroom_core juce::juce_audio_utils juce::juce_recommended_config_flags)
add_test(NAME endtoend COMMAND endtoend)
juce_add_console_app(shortcode PRODUCT_NAME "shortcode")
target_sources(shortcode PRIVATE tests/shortcode.cpp plugin/Processor.cpp plugin/Editor.cpp)
target_compile_definitions(shortcode PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1 JucePlugin_Name="SameRoom" SAMEROOM_VERSION="${PROJECT_VERSION}")
target_link_libraries(shortcode PRIVATE sameroom_core juce::juce_audio_utils juce::juce_recommended_config_flags)
juce_add_console_app(relaycheck PRODUCT_NAME "relaycheck")
target_sources(relaycheck PRIVATE tests/relaycheck.cpp)
target_compile_definitions(relaycheck PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(relaycheck PRIVATE sameroom_core juce::juce_data_structures juce::juce_recommended_config_flags)
juce_add_console_app(samplerate PRODUCT_NAME "samplerate")
target_sources(samplerate PRIVATE tests/samplerate.cpp plugin/Processor.cpp plugin/Editor.cpp)
target_compile_definitions(samplerate PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_Name="SameRoom" SAMEROOM_VERSION="${PROJECT_VERSION}")
target_link_libraries(samplerate PRIVATE sameroom_core juce::juce_audio_utils juce::juce_recommended_config_flags)
add_test(NAME samplerate COMMAND samplerate)
juce_add_console_app(guide PRODUCT_NAME "guide")
target_sources(guide PRIVATE tests/guide.cpp)
target_compile_definitions(guide PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(guide PRIVATE sameroom_core juce::juce_core juce::juce_recommended_config_flags)
add_test(NAME guide COMMAND guide)
