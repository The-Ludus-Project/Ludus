# Shared configure-time diagnostics for source builds and installed SDK helpers.
include_guard(GLOBAL)

function(ludus_dependency_error feature dependency detail recovery)
    message(FATAL_ERROR
        "Ludus setup problem: ${feature} requires ${dependency}.\n"
        "${detail}\n\n"
        "How to fix:\n  ${recovery}\n\n"
        "Then rerun CMake Configure (VS Code: CMake: Configure).\n"
        "Configuration does not download or repair dependencies automatically.")
endfunction()

# Require a host executable, resolve command names through PATH, and return its
# absolute path so Ninja never interprets a command name as a source dependency.
# Version probes are bounded and never run target-platform binaries. Each resolved path and probe
# argument set runs once per configure: shader helpers call this for every target, and the global
# property that records a success is not cached, so the next configure probes the tool again.
function(ludus_require_tool variable feature recovery)
    # Bounds a hung tool. A working one can need more than 10 seconds to start on a loaded host.
    # Set here because include_guard(GLOBAL) hides file-scope variables from sibling directories.
    set(probe_timeout_seconds 120)
    set(value "${${variable}}")
    unset(resolved)
    find_program(resolved NAMES "${value}" NO_CACHE NO_CMAKE_FIND_ROOT_PATH)
    if(NOT value OR NOT resolved OR IS_DIRECTORY "${value}")
        ludus_dependency_error("${feature}" "${variable}"
            "Missing or non-executable tool: '${value}' (setting ${variable})."
            "${recovery}\n  If already installed, set ${variable} to its host executable path.")
    endif()
    string(SHA256 probe_key "${resolved};${ARGN}")
    get_property(is_probed GLOBAL PROPERTY "LUDUS_TOOL_PROBE_${probe_key}")
    if(ARGN AND NOT is_probed)
        execute_process(COMMAND "${resolved}" ${ARGN} RESULT_VARIABLE result
            OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT ${probe_timeout_seconds})
        if(NOT result STREQUAL "0")
            ludus_dependency_error("${feature}" "${variable}"
                "Cannot run '${resolved}': ${result}\n${output}${error}"
                "${recovery}\n  Check host architecture, permissions and shared libraries, or update ${variable}.")
        endif()
        set_property(GLOBAL PROPERTY "LUDUS_TOOL_PROBE_${probe_key}" TRUE)
    endif()
    set(${variable} "${resolved}" PARENT_SCOPE)
endfunction()

function(ludus_require_file path feature recovery)
    if(NOT EXISTS "${path}" OR IS_DIRECTORY "${path}")
        ludus_dependency_error("${feature}" "an input file"
            "Missing file: '${path}'." "${recovery}")
    endif()
endfunction()

# Macro keeps FindPython3's imported targets and variables in the caller scope.
macro(ludus_require_python feature)
    # Shader and graph recipes run in separate function scopes. FindPython3
    # starts Python even on a cache hit. Reuse a compatible discovery inherited
    # from the caller, but never carry a probe across CMake configurations.
    set(_ludus_python_location "")
    if(TARGET Python3::Interpreter)
        get_target_property(_ludus_python_location Python3::Interpreter IMPORTED_LOCATION)
    endif()
    if(NOT Python3_FOUND OR NOT Python3_Interpreter_FOUND OR
       NOT Python3_VERSION VERSION_GREATER_EQUAL "3.10" OR
       NOT "${Python3_EXECUTABLE}" STREQUAL "${_ludus_python_location}" OR
       NOT EXISTS "${Python3_EXECUTABLE}")
        find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
    endif()
    unset(_ludus_python_location)
    if(NOT Python3_FOUND)
        ludus_dependency_error("${feature}" "Python 3.10 or newer"
            "No usable host Python interpreter was found. Python3_EXECUTABLE='${Python3_EXECUTABLE}'."
            "Install Python 3.10+; set Python3_EXECUTABLE to its executable path.")
    endif()
endmacro()
