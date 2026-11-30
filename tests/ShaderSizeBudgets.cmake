# Fails when a built shader outgrows its budget (engine/render/shaders/ShaderSizeBudgets.txt).
#
# Surface shaders are compiled by the driver once per pipeline variant, and a cold start waits for those compiles: their
# SPIR-V size is a load-time cost, which grows silently (an unrolled loop or a second call site of a large function can
# double a shader). Raise a budget deliberately, after measuring a cold start (docs/LOAD_TIMES.md); find what grew with
# tools/Report-ShaderSize.py.
#
# Usage: cmake -DSHADER_DIR=<built shaders> -DBUDGETS=<budget file> -P ShaderSizeBudgets.cmake
if (NOT SHADER_DIR OR NOT BUDGETS)
    message(FATAL_ERROR "ShaderSizeBudgets.cmake needs -DSHADER_DIR and -DBUDGETS")
endif()

file(STRINGS "${BUDGETS}" lines)
set(failures "")
set(checked 0)
foreach(line IN LISTS lines)
    string(STRIP "${line}" line)
    if (line STREQUAL "" OR line MATCHES "^#")
        continue()
    endif()
    if (NOT line MATCHES "^([^ \t]+)[ \t]+([0-9]+)$")
        message(FATAL_ERROR "Malformed budget line: '${line}' (expected '<file> <bytes>')")
    endif()
    set(name "${CMAKE_MATCH_1}")
    set(budget "${CMAKE_MATCH_2}")
    set(path "${SHADER_DIR}/${name}")
    if (NOT EXISTS "${path}")
        string(APPEND failures "  ${name}: not built\n")
        continue()
    endif()
    file(SIZE "${path}" size)
    math(EXPR checked "${checked} + 1")
    if (size GREATER budget)
        math(EXPR over "(${size} - ${budget}) * 100 / ${budget}")
        string(APPEND failures "  ${name}: ${size} bytes, budget ${budget} (${over}% over)\n")
    endif()
endforeach()

if (NOT failures STREQUAL "")
    message(FATAL_ERROR "Shaders over their size budget:\n${failures}")
endif()
message(STATUS "${checked} shaders within their size budgets")
