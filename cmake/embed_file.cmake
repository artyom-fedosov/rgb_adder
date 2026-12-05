# Turns any file into a C++ header with a byte array, so shaders are built into
# the executable instead of being loaded from disk at run time.
#
# Run as a script:  cmake -DINPUT=in -DOUTPUT=out.h -DNAME=symbol -P embed_file.cmake
# Produces:         alignas(4) static const unsigned char symbol[] = {...};
#                   static const std::size_t symbol_size = ...;
# A zero byte is appended after the data (not counted in _size), so text
# shaders can also be used as C strings.

file(READ "${INPUT}" hex HEX)
string(LENGTH "${hex}" hexLength)
math(EXPR size "${hexLength} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
# Break the array into lines of 16 bytes for readability. (CMake regexes have
# no {16} repetition, so the pattern is built by repeating "0x..,".)
string(REPEAT "0x..," 16 sixteenBytes)
string(REGEX REPLACE "(${sixteenBytes})" "\\1\n    " bytes "${bytes}")
get_filename_component(inputName "${INPUT}" NAME)

file(WRITE "${OUTPUT}"
"// Generated from ${inputName} by cmake/embed_file.cmake. Do not edit.
#pragma once
#include <cstddef>

alignas(4) static const unsigned char ${NAME}[] = {
    ${bytes}0x00
};
static const std::size_t ${NAME}_size = ${size};
")
