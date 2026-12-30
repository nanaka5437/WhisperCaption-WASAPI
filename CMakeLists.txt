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

# speech.cpp (https://github.com/nyosegawa/speech.cpp) runs Parakeet with
# Silero VAD. Its release archive for Windows (speech-<version>-windows-x64-vulkan.zip),
# extracted, has speech.h, speech.lib and the DLLs. Empty: built without it.
set(SPEECH_CPP_DIR "" CACHE PATH "Extracted speech.cpp release for Windows x64. Empty: no Parakeet engine.")
if(SPEECH_CPP_DIR)
    foreach(file speech.h speech.lib speech.dll ggml.dll ggml-base.dll)
        if(NOT EXISTS "${SPEECH_CPP_DIR}/${file}")
            message(FATAL_ERROR "${file} not found in SPEECH_CPP_DIR (${SPEECH_CPP_DIR})")
        endif()
    endforeach()
endif()
# Adds the Parakeet engine to a target that has the Recognizer.
function(add_speech_engine target)
    if(SPEECH_CPP_DIR)
        target_sources(${target} PRIVATE src/SpeechEngine.cpp)
        target_include_directories(${target} PRIVATE "${SPEECH_CPP_DIR}")
        target_compile_definitions(${target} PRIVATE WHISPERCAPTION_SPEECH SPEECH_SHARED)
        target_link_libraries(${target} PRIVATE "${SPEECH_CPP_DIR}/speech.lib")
        target_link_options(${target} PRIVATE /DELAYLOAD:speech.dll)
    endif()
endfunction()
add_speech_engine(WhisperCaption-WASAPI)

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

# speech.cpp has its own ggml, a fork, in DLLs named as whisper.cpp's. They go
# in the speech folder, and a process loads one engine or the other.
if(SPEECH_CPP_DIR)
    file(GLOB _speech_dlls "${SPEECH_CPP_DIR}/*.dll")
    foreach(_dll ${_speech_dlls})
        get_filename_component(_name "${_dll}" NAME)
        set(_dll_dst "${_app_output_dir}/speech/${_name}")
        add_custom_command(
            OUTPUT "${_dll_dst}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_app_output_dir}/speech"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}" "${_dll_dst}"
            DEPENDS "${_dll}"
            VERBATIM)
        list(APPEND _runtime_outputs "${_dll_dst}")
    endforeach()
endif()

add_custom_target(WhisperCaption-WASAPI-runtime ALL DEPENDS ${_runtime_outputs})
add_dependencies(WhisperCaption-WASAPI WhisperCaption-WASAPI-runtime)

# Unit tests of the header-only helpers. Build them with the app, then run
# ctest --test-dir <build folder> (add -C Release with a multi-config generator).
enable_testing()
foreach(test_name AudioBuffer CaptionTiming Resampler SpeechCheck)
    add_executable(test-${test_name} tests/${test_name}.cpp)
    target_compile_features(test-${test_name} PRIVATE cxx_std_20)
    target_compile_options(test-${test_name} PRIVATE /utf-8 /W4)
    set_target_properties(test-${test_name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests")
    add_test(NAME ${test_name} COMMAND test-${test_name})
endforeach()
add_test(NAME setup COMMAND powershell -NoProfile -ExecutionPolicy Bypass
    -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/setup.ps1")

# Transcription through the Recognizer and an engine with a real model, for
# example -DWHISPERCAPTION_TEST_MODEL=C:/models/ggml-base.en.bin. Each test is
# a process of its own, as a process can load only one engine.
set(WHISPERCAPTION_TEST_MODEL "" CACHE FILEPATH
    "ggml model for the transcription tests (an English or multilingual one). Empty: no test.")
# The Parakeet engine, with its own model, VAD model and Japanese speech.
set(WHISPERCAPTION_TEST_SPEECH_MODEL "" CACHE FILEPATH
    "speech.cpp recognition model for the Parakeet tests (e.g. parakeet-tdt_ctc-0.6B-ja-Q8_0.gguf). Empty: no test.")
set(WHISPERCAPTION_TEST_SPEECH_VAD "" CACHE FILEPATH "Silero VAD model of speech.cpp for those tests")
set(WHISPERCAPTION_TEST_SPEECH_WAV "" CACHE FILEPATH "16 kHz mono 16-bit WAV for those tests")
set(WHISPERCAPTION_TEST_SPEECH_EXPECT "" CACHE STRING "A word the transcript of that WAV must contain")
set(WHISPERCAPTION_TEST_SPEECH_GAP "" CACHE STRING
    "Seconds into a sentence of that WAV to cut it at, and a word before the cut, as 3.2;word. Empty: no gap test.")
if(WHISPERCAPTION_TEST_MODEL OR (SPEECH_CPP_DIR AND WHISPERCAPTION_TEST_SPEECH_MODEL))
    add_executable(test-transcribe tests/Transcribe.cpp
        src/Recognizer.cpp src/WhisperEngine.cpp src/Translator.cpp)
    target_compile_features(test-transcribe PRIVATE cxx_std_20)
    target_compile_definitions(test-transcribe PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(test-transcribe PRIVATE /utf-8 /W4)
    target_link_libraries(test-transcribe PRIVATE whisper ggml delayimp windowsapp)
    target_link_options(test-transcribe PRIVATE /DELAYLOAD:whisper.dll /DELAYLOAD:ggml.dll)
    add_speech_engine(test-transcribe)
    set_target_properties(test-transcribe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests")
    add_dependencies(test-transcribe WhisperCaption-WASAPI-runtime)
endif()
if(WHISPERCAPTION_TEST_MODEL)
    set(_jfk "${WHISPER_CPP_DIR}/samples/jfk.wav")
    add_test(NAME transcribe COMMAND test-transcribe "${_app_output_dir}"
        "${WHISPERCAPTION_TEST_MODEL}" "${_jfk}" whole country)
    # The first 6.5 s end inside "ask not what your country can do for you",
    # with no pause to commit it: only the commit before the gap keeps it.
    add_test(NAME transcribe_gap COMMAND test-transcribe "${_app_output_dir}"
        "${WHISPERCAPTION_TEST_MODEL}" "${_jfk}" gap 6.5 country)
    set_tests_properties(transcribe transcribe_gap PROPERTIES TIMEOUT 300)
endif()
if(SPEECH_CPP_DIR AND WHISPERCAPTION_TEST_SPEECH_MODEL)
    foreach(var WHISPERCAPTION_TEST_SPEECH_VAD WHISPERCAPTION_TEST_SPEECH_WAV WHISPERCAPTION_TEST_SPEECH_EXPECT)
        if(NOT ${var})
            message(FATAL_ERROR "WHISPERCAPTION_TEST_SPEECH_MODEL needs ${var}")
        endif()
    endforeach()
    add_test(NAME transcribe_speech COMMAND test-transcribe "${_app_output_dir}"
        "${WHISPERCAPTION_TEST_SPEECH_MODEL}" "${WHISPERCAPTION_TEST_SPEECH_WAV}" whole
        "${WHISPERCAPTION_TEST_SPEECH_EXPECT}" "vad=${WHISPERCAPTION_TEST_SPEECH_VAD}" lang=ja)
    set_tests_properties(transcribe_speech PROPERTIES TIMEOUT 300)
    if(WHISPERCAPTION_TEST_SPEECH_GAP)
        list(LENGTH WHISPERCAPTION_TEST_SPEECH_GAP _gap_len)
        if(NOT _gap_len EQUAL 2)
            message(FATAL_ERROR "WHISPERCAPTION_TEST_SPEECH_GAP must be a 2-element list: '<seconds>;<word>'")
        endif()
        list(GET WHISPERCAPTION_TEST_SPEECH_GAP 0 _seconds)
        list(GET WHISPERCAPTION_TEST_SPEECH_GAP 1 _word)
        add_test(NAME transcribe_speech_gap COMMAND test-transcribe "${_app_output_dir}"
            "${WHISPERCAPTION_TEST_SPEECH_MODEL}" "${WHISPERCAPTION_TEST_SPEECH_WAV}" gap ${_seconds}
            "${_word}" "vad=${WHISPERCAPTION_TEST_SPEECH_VAD}" lang=ja)
        set_tests_properties(transcribe_speech_gap PROPERTIES TIMEOUT 300)
    endif()
endif()
