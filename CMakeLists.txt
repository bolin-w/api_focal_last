cmake_minimum_required(VERSION 3.16)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" FH_CODEC_VERSION_RAW)
string(STRIP "${FH_CODEC_VERSION_RAW}" FH_CODEC_VERSION)
project(FHSpeechCodec VERSION ${FH_CODEC_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FH_CODEC_BUILD_DEMO "Build the batch demo executable." ON)
option(FH_CODEC_INSTALL "Enable install rules." ON)

set(PROJECT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(FH_CODEC_PUBLIC_HEADERS
    include/api_decode.h
    include/api_encode.h
)

include_directories(${PROJECT_ROOT}/include)

if(ANDROID)
    message(STATUS "Configuring FHSpeechCodec for Android ABI: ${ANDROID_ABI}")
    if(NOT ANDROID_ABI STREQUAL "arm64-v8a")
        message(FATAL_ERROR "This deployment build only supports Android ABI arm64-v8a.")
    endif()

    set(ANDROID_DEP_DIR "${PROJECT_ROOT}/android_libs")
    set(CURRENT_ARCH_DIR "${ANDROID_DEP_DIR}/${ANDROID_ABI}")

    include_directories(${ANDROID_DEP_DIR}/include/onnxruntime/include/onnxruntime/core/session)
    include_directories(${ANDROID_DEP_DIR}/include/onnxruntime/include)
    include_directories(${ANDROID_DEP_DIR}/include)
    include_directories(${ANDROID_DEP_DIR}/include/openssl)

    set(LIB_ONNX_PATH "${CURRENT_ARCH_DIR}/libonnxruntime.so")
    set(LIB_CRYPTO_PATH "${CURRENT_ARCH_DIR}/libcrypto.so")
    set(LIB_WEBRTC_POSTPROCESS_PATH "${CURRENT_ARCH_DIR}/libwebrtc_postprocess.so")

    find_library(LOG_LIB log)
    find_library(ANDROID_LIB android)
    set(SYS_LIBS ${LOG_LIB} ${ANDROID_LIB})
elseif(WIN32)
    add_compile_definitions(BUILDING_FH_DLL)
    add_compile_options(/utf-8)

    set(WIN_DEP_DIR "${PROJECT_ROOT}/windows_libs")
    include_directories(${WIN_DEP_DIR}/include)
    include_directories(${WIN_DEP_DIR}/include/onnxruntime/core/session)

    set(LIB_ONNX_PATH "${WIN_DEP_DIR}/lib/onnxruntime.lib")
    set(LIB_CRYPTO_PATH "${WIN_DEP_DIR}/lib/libcrypto.lib")
    set(LIB_WEBRTC_POSTPROCESS_PATH "${WIN_DEP_DIR}/lib/webrtc_postprocess.lib")
    set(SYS_LIBS "")
else()
    message(STATUS "Configuring FHSpeechCodec for Linux.")

    set(LOCAL_LIB_DIR "${PROJECT_ROOT}/lib")
    set(LOCAL_INC_DIR "${PROJECT_ROOT}/include")

    include_directories(${LOCAL_INC_DIR}/onnxruntime/include/onnxruntime/core/session)
    include_directories(${LOCAL_INC_DIR}/onnxruntime)
    include_directories(${LOCAL_INC_DIR}/openssl)

    set(LIB_ONNX_PATH "${LOCAL_LIB_DIR}/libonnxruntime.so.1.18.0")
    set(LIB_CRYPTO_PATH "${LOCAL_LIB_DIR}/libcrypto.so.3")
    set(LIB_WEBRTC_POSTPROCESS_PATH "${LOCAL_LIB_DIR}/libwebrtc_postprocess.so")
    set(SYS_LIBS pthread dl)
endif()

add_library(lib_onnx SHARED IMPORTED GLOBAL)
set_target_properties(lib_onnx PROPERTIES IMPORTED_LOCATION "${LIB_ONNX_PATH}")

add_library(lib_crypto UNKNOWN IMPORTED GLOBAL)
set_target_properties(lib_crypto PROPERTIES IMPORTED_LOCATION "${LIB_CRYPTO_PATH}")

add_library(lib_webrtc_postprocess SHARED IMPORTED GLOBAL)
set_target_properties(lib_webrtc_postprocess PROPERTIES IMPORTED_LOCATION "${LIB_WEBRTC_POSTPROCESS_PATH}")

set(LIB_SOURCES
    src/api_encode.cpp
    src/api_decode.cpp
    src/readmodel.cpp
)

add_library(fh_codec SHARED ${LIB_SOURCES})

target_link_libraries(fh_codec
    PRIVATE
        lib_onnx
        lib_crypto
        lib_webrtc_postprocess
        ${SYS_LIBS}
)

target_compile_options(fh_codec PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-fvisibility=hidden>
    $<$<CXX_COMPILER_ID:GNU,Clang>:-fvisibility-inlines-hidden>
)

if(ANDROID)
    target_compile_options(fh_codec PRIVATE
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-DNDEBUG>
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>
        $<$<CONFIG:Release>:-mcpu=cortex-a53>
        $<$<CONFIG:Release>:-mtune=cortex-a53>
    )
    target_link_options(fh_codec PRIVATE $<$<CONFIG:Release>:-Wl,--gc-sections>)
endif()

set_target_properties(fh_codec PROPERTIES
    OUTPUT_NAME "speech_bl_fmn"
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(FH_CODEC_BUILD_DEMO)
    add_executable(fh_codec_demo main.cpp)
    target_link_libraries(fh_codec_demo PRIVATE fh_codec)
    set_target_properties(fh_codec_demo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()

if(FH_CODEC_INSTALL)
    include(GNUInstallDirs)

    install(TARGETS fh_codec
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    install(FILES ${FH_CODEC_PUBLIC_HEADERS}
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/fh_codec
    )

    install(FILES README.md
        DESTINATION ${CMAKE_INSTALL_DOCDIR}
        OPTIONAL
    )
endif()
