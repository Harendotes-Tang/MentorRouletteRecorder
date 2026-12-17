# Check at test time. A shared-folder request can never fall back to the local desktop.
cmake_minimum_required(VERSION 3.21)
if(NOT "$ENV{MR_FOREGROUND_TEST_SHARE}" STREQUAL "" OR NOT "$ENV{MR_FOREGROUND_TEST_MACHINE}" STREQUAL "")
    set(python "$ENV{MR_PYTHON_EXE}")
    if(NOT python)
        set(python python)
    endif()
    execute_process(COMMAND "${python}" -I -B "${CMAKE_CURRENT_LIST_DIR}/../../../scripts/foreground-tests.py"
        --share "$ENV{MR_FOREGROUND_TEST_SHARE}" --machine "$ENV{MR_FOREGROUND_TEST_MACHINE}"
        --test "MentorRecorder${MR_SUITE}Native_${MR_CASE}" --binary "${MR_COMMAND}" --log "${MR_LOG}"
        RESULT_VARIABLE result)
    if("${result}" STREQUAL "0")
        return()
    elseif("${result}" STREQUAL "3")
        message(FATAL_ERROR "FOREGROUND_TEST_FAILED: ${MR_SUITE}.${MR_CASE} failed on the worker, see ${MR_LOG}")
    endif()
elseif(CMAKE_HOST_WIN32 AND "$ENV{GITHUB_ACTIONS}" STREQUAL "true" AND
       "$ENV{RUNNER_ENVIRONMENT}" STREQUAL "github-hosted" AND "$ENV{RUNNER_OS}" STREQUAL "Windows")
    execute_process(COMMAND "${MR_COMMAND}" "${MR_SUITE}" "${MR_CASE}" -o "${MR_LOG},txt"
        TIMEOUT 120 RESULT_VARIABLE result)
    if(NOT "${result}" STREQUAL "0")
        message(FATAL_ERROR "${MR_SUITE}.${MR_CASE} failed (${result}), see ${MR_LOG}")
    endif()
    return()
endif()

message(FATAL_ERROR "FOREGROUND_TEST_INCOMPLETE: ${MR_SUITE}.${MR_CASE} requires a verified result from a dedicated Windows test machine. Local fallback is disabled.")
