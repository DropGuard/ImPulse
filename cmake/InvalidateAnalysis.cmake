# Ninja shares producer edges across targets, even for a no-op native build.
# Retain the last verdict for inspection, outside the current CI report glob.
set(report "${CMAKE_BINARY_DIR}/analysis/full-report.json")
if(EXISTS "${report}")
    file(READ "${report}" content)
    string(JSON status ERROR_VARIABLE error GET "${content}" status)
    if(error OR status STREQUAL "passed")
        file(RENAME "${report}" "${CMAKE_BINARY_DIR}/analysis/previous-full.json")
    endif()
endif()
