# MIT License
#
# Copyright (c) 2026 Advanced Micro Devices, Inc. All rights reserved.
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

# End-to-end command-line tests that run the minimap2 binary (one CTest per case)

find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
    message(STATUS "Python3 not found; skipping minimap2 CLI tests")
    return()
endif()

set(_cli_runner ${CMAKE_CURRENT_SOURCE_DIR}/cli_cases.py)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_cli_runner})

execute_process(
    COMMAND ${Python3_EXECUTABLE} ${_cli_runner} --list
    OUTPUT_VARIABLE _cli_cases
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _cli_rc
)
if(NOT _cli_rc EQUAL 0)
    message(FATAL_ERROR "Failed to list CLI test cases from ${_cli_runner}")
endif()
string(REPLACE "\n" ";" _cli_cases "${_cli_cases}")

set(_cli_gpu_flag "")
if(GPU STREQUAL "AMD" OR GPU STREQUAL "NVIDIA")
    set(_cli_gpu_flag --gpu)
endif()

foreach(_case IN LISTS _cli_cases)
    add_test(NAME cli.${_case}
        COMMAND ${Python3_EXECUTABLE} ${_cli_runner}
                --mm2 $<TARGET_FILE:minimap2_tool>
                --src ${CMAKE_SOURCE_DIR}
                --workdir ${CMAKE_CURRENT_BINARY_DIR}/${_case}
                --case ${_case}
                ${_cli_gpu_flag}
    )
    set_tests_properties(cli.${_case} PROPERTIES
        TIMEOUT 600
        SKIP_RETURN_CODE 77
        LABELS cli
    )
    if(_case MATCHES "^gpu_")
        set_tests_properties(cli.${_case} PROPERTIES RESOURCE_LOCK gpu)
    endif()
endforeach()
