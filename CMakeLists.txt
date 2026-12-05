cmake_minimum_required(VERSION 3.21)
project(rgb_adder LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # lets editors/clangd find generated headers
set(CMAKE_AUTOMOC ON)                  # Qt's meta-object compiler (signals/slots)

# Debug by default: GPU validation/debug layer + CPU check of every result.
# (Multi-config generators like Visual Studio and Xcode choose at build time.)
get_property(isMultiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT isMultiConfig AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

find_package(Qt6 REQUIRED COMPONENTS Gui Qml Quick)

# ---------------------------------------------------------------------------
# Pick the GPU backends for this platform
# ---------------------------------------------------------------------------
# Linux, FreeBSD and Android get two: Vulkan, and OpenGL (OpenGL ES on
# Android) as the run-time fallback. The choice between them happens at run
# time in src/image_processor.cpp.
if(APPLE)  # macOS and iOS
    set(GPU_BACKENDS Metal)
elseif(WIN32)
    set(GPU_BACKENDS D3D12)
elseif(UNIX)  # Linux, FreeBSD, Android and other Unix-like systems
    option(RGB_ADDER_VULKAN "Build the Vulkan backend" ON)
    option(RGB_ADDER_OPENGL "Build the OpenGL fallback backend" ON)
    set(GPU_BACKENDS "")
    if(RGB_ADDER_VULKAN)
        # Only the headers and glslc are needed: libvulkan is loaded at run time.
        if(ANDROID)
            # The Android NDK has the Vulkan headers in its sysroot (found
            # automatically) and glslc in shader-tools/<host>/.
            file(GLOB _ndk_shader_tools "${ANDROID_NDK}/shader-tools/*")
            find_program(GLSLC_EXECUTABLE glslc HINTS ${_ndk_shader_tools} NO_CMAKE_FIND_ROOT_PATH)
            if(GLSLC_EXECUTABLE)
                add_library(vulkan_headers INTERFACE)  # nothing to add: sysroot
                set(VULKAN_HEADERS vulkan_headers)
                set(GLSLC ${GLSLC_EXECUTABLE})
            endif()
        else()
            find_package(Vulkan COMPONENTS glslc)
            if(Vulkan_FOUND AND Vulkan_glslc_FOUND)
                set(VULKAN_HEADERS Vulkan::Headers)
                set(GLSLC Vulkan::glslc)
            endif()
        endif()
        if(GLSLC)
            list(APPEND GPU_BACKENDS Vulkan)
        else()
            message(WARNING "Vulkan headers or glslc not found: building without the Vulkan backend")
        endif()
    endif()
    if(RGB_ADDER_OPENGL)
        list(APPEND GPU_BACKENDS OpenGL)
    endif()
else()
    message(FATAL_ERROR "Unsupported platform: ${CMAKE_SYSTEM_NAME}")
endif()
if(NOT GPU_BACKENDS)
    message(FATAL_ERROR "No GPU backend enabled")
endif()
message(STATUS "GPU backends (in order of preference): ${GPU_BACKENDS}")

# Shaders are embedded into the executable as byte arrays (see
# cmake/embed_file.cmake), so the program doesn't need any files next to it.
set(GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
function(embed_file input output symbol)
    add_custom_command(
        OUTPUT  ${output}
        COMMAND ${CMAKE_COMMAND} -DINPUT=${input} -DOUTPUT=${output} -DNAME=${symbol}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake
        DEPENDS ${input} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake
        COMMENT "Embedding ${input}")
endfunction()

# The GPU code (backend selection + backends) is a library shared by the app
# and the command-line self-test.
set(SOURCES
    src/image_processor.cpp
    src/image_processor.h
    src/selftest.cpp
    src/selftest.h)
set(LIBS Qt6::Gui)
set(DEFINES "")

if("Vulkan" IN_LIST GPU_BACKENDS)
    # GLSL -> SPIR-V with glslc at build time, then embed the SPIR-V.
    set(SPV ${GENERATED_DIR}/add_rgb.comp.spv)
    add_custom_command(
        OUTPUT  ${SPV}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${GENERATED_DIR}
        COMMAND ${GLSLC} ${CMAKE_CURRENT_SOURCE_DIR}/shaders/add_rgb.comp -o ${SPV}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/add_rgb.comp
        COMMENT "Compiling add_rgb.comp -> SPIR-V")
    embed_file(${SPV} ${GENERATED_DIR}/add_rgb_spv.h add_rgb_spv)
    list(APPEND SOURCES
        src/vulkan/vulkan_loader.cpp
        src/vulkan/vulkan_loader.h
        src/vulkan/vulkan_processor.cpp
        src/vulkan/vulkan_processor.h
        ${GENERATED_DIR}/add_rgb_spv.h)
    # Vulkan::Headers, not Vulkan::Vulkan: we don't link libvulkan, we dlopen
    # it (src/vulkan/vulkan_loader.cpp), so the app starts without it.
    list(APPEND LIBS ${VULKAN_HEADERS} ${CMAKE_DL_LIBS})
    list(APPEND DEFINES RGB_ADDER_HAVE_VULKAN VK_NO_PROTOTYPES)
endif()

if("OpenGL" IN_LIST GPU_BACKENDS)
    find_package(Qt6 REQUIRED COMPONENTS OpenGL)  # context creation + GL function loading
    # GLSL source is embedded and compiled at run time by the OpenGL driver.
    embed_file(${CMAKE_CURRENT_SOURCE_DIR}/shaders/add_rgb_gl.comp
               ${GENERATED_DIR}/add_rgb_gl.h add_rgb_gl)
    list(APPEND SOURCES
        src/opengl/opengl_processor.cpp
        ${GENERATED_DIR}/add_rgb_gl.h)
    list(APPEND LIBS Qt6::OpenGL)
    list(APPEND DEFINES RGB_ADDER_HAVE_OPENGL)
endif()

if("Metal" IN_LIST GPU_BACKENDS)
    enable_language(OBJCXX)
    # Metal shader source is embedded and compiled at run time by Metal.
    embed_file(${CMAKE_CURRENT_SOURCE_DIR}/shaders/add_rgb.metal
               ${GENERATED_DIR}/add_rgb_metal.h add_rgb_metal)
    list(APPEND SOURCES
        src/metal/metal_processor.mm
        ${GENERATED_DIR}/add_rgb_metal.h)
    set_source_files_properties(src/metal/metal_processor.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")  # automatic reference counting
    list(APPEND LIBS "-framework Metal" "-framework Foundation")
    list(APPEND DEFINES RGB_ADDER_HAVE_METAL)
endif()

if("D3D12" IN_LIST GPU_BACKENDS)
    # HLSL source is embedded and compiled at run time by D3DCompiler.
    embed_file(${CMAKE_CURRENT_SOURCE_DIR}/shaders/add_rgb.hlsl
               ${GENERATED_DIR}/add_rgb_hlsl.h add_rgb_hlsl)
    list(APPEND SOURCES
        src/d3d12/d3d12_processor.cpp
        ${GENERATED_DIR}/add_rgb_hlsl.h)
    list(APPEND LIBS d3d12 dxgi d3dcompiler)
    list(APPEND DEFINES RGB_ADDER_HAVE_D3D12)
endif()

if(MSVC)
    set(WARNING_FLAGS /W4 /utf-8)
else()
    set(WARNING_FLAGS -Wall -Wextra -Wno-missing-field-initializers)
endif()

add_library(gpu_backends STATIC ${SOURCES})
target_include_directories(gpu_backends PUBLIC src PRIVATE ${GENERATED_DIR})
target_link_libraries(gpu_backends PUBLIC ${LIBS})
target_compile_definitions(gpu_backends PRIVATE ${DEFINES})
target_compile_options(gpu_backends PRIVATE ${WARNING_FLAGS})

# The app. qt_add_executable: on Android it builds the shared library that
# goes into the APK. WIN32 = GUI app without a console window on Windows;
# MACOSX_BUNDLE = build a proper .app bundle on macOS.
qt_add_executable(rgb_adder WIN32 MACOSX_BUNDLE src/main.cpp)
# The QML user interface and the C++ class it talks to form a QML module,
# compiled into the executable (resource path qrc:/qt/qml/RgbAdder/).
set_source_files_properties(src/qml/Main.qml PROPERTIES QT_RESOURCE_ALIAS Main.qml)
qt_add_qml_module(rgb_adder
    URI RgbAdder
    VERSION 1.0
    RESOURCE_PREFIX /qt/qml
    QML_FILES src/qml/Main.qml
    SOURCES src/app_controller.cpp src/app_controller.h)
target_link_libraries(rgb_adder PRIVATE gpu_backends Qt6::Qml Qt6::Quick)
target_compile_options(rgb_adder PRIVATE ${WARNING_FLAGS})
set_target_properties(rgb_adder PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER org.example.rgb_adder
    MACOSX_BUNDLE_BUNDLE_NAME "RGB Adder"
    # Android (Qt 6.8+)
    QT_ANDROID_PACKAGE_NAME org.example.rgb_adder
    QT_ANDROID_APP_NAME "GPU RGB Adder"
    QT_ANDROID_VERSION_NAME 0.2.0
    QT_ANDROID_VERSION_CODE 2)
if(IOS)
    # iOS bundle IDs may not contain "_". Version numbers go into Info.plist,
    # which qt_add_executable generates.
    set_target_properties(rgb_adder PROPERTIES
        MACOSX_BUNDLE_GUI_IDENTIFIER org.example.rgbadder
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER org.example.rgbadder
        MACOSX_BUNDLE_SHORT_VERSION_STRING 0.2.0
        MACOSX_BUNDLE_BUNDLE_VERSION 2
        XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2")  # iPhone and iPad
    # Qt for iOS is linked statically: list the image format plugins to link.
    # iPhone photos are usually HEIC, which needs qtimageformats' macheif
    # plugin (it uses Apple's own decoder).
    set(_image_plugins "")
    foreach(_plugin QJpegPlugin QGifPlugin QMacHeifPlugin QWebpPlugin QTiffPlugin)
        if(TARGET Qt6::${_plugin})
            list(APPEND _image_plugins Qt6::${_plugin})
        endif()
    endforeach()
    message(STATUS "Image format plugins for iOS: ${_image_plugins}")
    qt_import_plugins(rgb_adder INCLUDE_BY_TYPE imageformats ${_image_plugins})
endif()

# Command-line self-test: runs the shader through the chosen backend and
# compares every byte with the CPU. Run it with `ctest` or directly.
# (Not on Android and iOS: there, `rgb_adder --selftest` does the same inside
# the app, since apps on phones can't be plain command-line programs.)
if(NOT ANDROID AND NOT IOS)
    add_executable(rgb_adder_selftest src/selftest_main.cpp)
    target_link_libraries(rgb_adder_selftest PRIVATE gpu_backends Qt6::Gui)
    target_compile_options(rgb_adder_selftest PRIVATE ${WARNING_FLAGS})
    enable_testing()
    add_test(NAME gpu_selftest COMMAND rgb_adder_selftest)
    set_tests_properties(gpu_selftest PROPERTIES SKIP_RETURN_CODE 77)
endif()

# ---------------------------------------------------------------------------
# Installation (used by the packaging steps in .github/workflows/build.yml)
# ---------------------------------------------------------------------------
# (Not on Android and iOS: packages there are made by the "apk" target and
# by xcodebuild, see .github/workflows/build.yml.)
include(GNUInstallDirs)
if(NOT ANDROID AND NOT IOS)
    install(TARGETS rgb_adder
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        BUNDLE  DESTINATION .)
endif()
if(UNIX AND NOT APPLE AND NOT ANDROID)
    # Desktop menu entry + icon (Linux/FreeBSD desktops, and the AppImage).
    install(FILES packaging/rgb_adder.desktop
            DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES packaging/rgb_adder.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps)
endif()
