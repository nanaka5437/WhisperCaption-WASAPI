cmake_minimum_required(VERSION 3.21)
project(WhisperCaptionWASAPI LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
        OR (DEFINED CMAKE_CXX_COMPILER_ARCHITECTURE_ID AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"))
    message(FATAL_ERROR "Build this application with the x64 MSVC toolchain on Windows.")
endif()

set(WHISPER_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp" CACHE PATH
    "whisper.cpp source tree")
if(NOT EXISTS "${WHISPER_CPP_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Run git submodule update --init, or set WHISPER_CPP_DIR.")
endif()

# GPU backends are selected with the usual options, -DGGML_CUDA=ON for NVIDIA
# or -DGGML_VULKAN=ON for AMD, Intel and NVIDIA GPUs and APUs. The backends are
# DLLs that the app loads at run time: without the CUDA runtime (or a Vulkan
# driver) the GPU backend is skipped and the CPU is used. The CPU backend is
# built for several instruction sets, and the best one for the PC is picked.
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
set(GGML_BACKEND_DL ON CACHE BOOL "" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
set(GGML_CPU_ALL_VARIANTS ON CACHE BOOL "" FORCE)
set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
add_subdirectory("${WHISPER_CPP_DIR}" whisper.cpp EXCLUDE_FROM_ALL)

set(DMLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/darkmodelib")
file(GLOB DMLIB_SOURCES CONFIGURE_DEPENDS "${DMLIB_DIR}/src/*.cpp")
if(NOT DMLIB_SOURCES)
    message(FATAL_ERROR "Run git submodule update --init for darkmodelib.")
endif()
add_library(darkmodelib STATIC ${DMLIB_SOURCES})
target_include_directories(darkmodelib PUBLIC "${DMLIB_DIR}/include")
target_compile_features(darkmodelib PRIVATE cxx_std_20)
target_compile_definitions(darkmodelib PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _DARKMODELIB_NO_INI_CONFIG)
target_compile_options(darkmodelib PRIVATE /utf-8)

add_executable(WhisperCaption-WASAPI WIN32 src/App.cpp src/CaptionLog.cpp src/AppSettings.cpp src/AppPicker.cpp src/AppPicker.rc src/Loopback.cpp
    src/Recognizer.cpp src/SettingsDialog.cpp src/Translator.cpp src/WhisperEngine.cpp)
set_property(SOURCE src/AppPicker.rc APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/WhisperCaption.ico")
target_compile_features(WhisperCaption-WASAPI PRIVATE cxx_std_20)
target_compile_definitions(WhisperCaption-WASAPI PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(WhisperCaption-WASAPI PRIVATE /utf-8 /W4)
target_link_libraries(WhisperCaption-WASAPI PRIVATE darkmodelib whisper ggml delayimp windowsapp
    ole32 uuid comdlg32 dwmapi gdi32 mmdevapi user32)
target_link_options(WhisperCaption-WASAPI PRIVATE /DELAYLOAD:whisper.dll /DELAYLOAD:ggml.dll)

get_property(_is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(_is_multi_config)
    set(_app_output_dir "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
else()
    set(_app_output_dir "${CMAKE_CURRENT_BINARY_DIR}")
endif()

set(_runtime_outputs)
set(_setup_dst "${_app_output_dir}/setup.ps1")
add_custom_command(
    OUTPUT "${_setup_dst}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_app_output_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/setup.ps1" "${_setup_dst}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/setup.ps1"
    VERBATIM)
list(APPEND _runtime_outputs "${_setup_dst}")

foreach(target whisper ggml ggml-base ${GGML_AVAILABLE_BACKENDS})
    if(TARGET ${target})
        get_target_property(_out_name ${target} OUTPUT_NAME)
        if(NOT _out_name)
            set(_out_name "${target}")
        endif()
        set(_dll_dst "${_app_output_dir}/${_out_name}.dll")
        add_custom_command(
            OUTPUT "${_dll_dst}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_app_output_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:${target}>" "${_dll_dst}"
            DEPENDS ${target} "$<TARGET_FILE:${target}>"
            VERBATIM)
        list(APPEND _runtime_outputs "${_dll_dst}")
    endif()
endforeach()

add_custom_target(WhisperCaption-WASAPI-runtime ALL DEPENDS ${_runtime_outputs})
add_dependencies(WhisperCaption-WASAPI WhisperCaption-WASAPI-runtime)

# Unit tests of the header-only helpers. Build them with the app, then run
# ctest --test-dir <build folder> (add -C Release with a multi-config generator).
enable_testing()
foreach(test_name AudioBuffer CaptionTiming Resampler)
    add_executable(test-${test_name} tests/${test_name}.cpp)
    target_compile_features(test-${test_name} PRIVATE cxx_std_20)
    target_compile_options(test-${test_name} PRIVATE /utf-8 /W4)
    set_target_properties(test-${test_name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests")
    add_test(NAME ${test_name} COMMAND test-${test_name})
endforeach()
add_test(NAME setup COMMAND powershell -NoProfile -ExecutionPolicy Bypass
    -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/setup.ps1")

# Transcription through the Recognizer and the WhisperEngine with a real model,
# for example -DWHISPERCAPTION_TEST_MODEL=C:/models/ggml-base.en.bin.
set(WHISPERCAPTION_TEST_MODEL "" CACHE FILEPATH
    "ggml model for the transcription tests (an English or multilingual one). Empty: no test.")
if(WHISPERCAPTION_TEST_MODEL)
    add_executable(test-transcribe tests/Transcribe.cpp
        src/Recognizer.cpp src/WhisperEngine.cpp src/Translator.cpp)
    target_compile_features(test-transcribe PRIVATE cxx_std_20)
    target_compile_definitions(test-transcribe PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(test-transcribe PRIVATE /utf-8 /W4)
    target_link_libraries(test-transcribe PRIVATE whisper ggml delayimp windowsapp)
    target_link_options(test-transcribe PRIVATE /DELAYLOAD:whisper.dll /DELAYLOAD:ggml.dll)
    set_target_properties(test-transcribe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests")
    add_dependencies(test-transcribe WhisperCaption-WASAPI-runtime)
    set(_jfk "${WHISPER_CPP_DIR}/samples/jfk.wav")
    add_test(NAME transcribe COMMAND test-transcribe "${_app_output_dir}"
        "${WHISPERCAPTION_TEST_MODEL}" "${_jfk}" whole country)
    # The first 6.5 s end inside "ask not what your country can do for you",
    # with no pause to commit it: only the commit before the gap keeps it.
    add_test(NAME transcribe_gap COMMAND test-transcribe "${_app_output_dir}"
        "${WHISPERCAPTION_TEST_MODEL}" "${_jfk}" gap 6.5 country)
    set_tests_properties(transcribe transcribe_gap PROPERTIES TIMEOUT 300)
endif()
