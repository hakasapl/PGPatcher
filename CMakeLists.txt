cmake_minimum_required (VERSION 3.31)

#
# Project
#
set(PROJECT_NAME "PGPatcher")

#
# Using C++20 Standard for all modules
#
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

#
# Emit compile_commands.json, which clangd and scripts/run_clang_tidy.py both read
#
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

#
# MSVC / Windows SDK
#
add_compile_options("/Zc:__cplusplus")
if (POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<IF:$<AND:$<C_COMPILER_ID:MSVC>,$<CXX_COMPILER_ID:MSVC>>,$<$<CONFIG:Debug,RelWithDebInfo>:EditAndContinue>,$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>>")
endif()
cmake_policy(SET CMP0167 NEW)

# Disables conflicting min/max macros in Windows.h
add_compile_definitions(NOMINMAX)
add_compile_definitions(WIN32_LEAN_AND_MEAN)
add_compile_definitions(NOSOCKETTYPE)
add_compile_definitions(_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
add_compile_definitions(_WIN32_WINNT=0x0A00)
add_compile_definitions(UNICODE _UNICODE)

# Version

# if PG_VERSION is defined PG_PRERELEASE must also be defined, otherwise fail
if(DEFINED PG_VERSION AND NOT DEFINED PG_PRERELEASE)
  message(FATAL_ERROR "PG_VERSION is defined but PG_PRERELEASE is not defined. Please define both or neither.")
endif()

if (DEFINED PG_PRERELEASE AND NOT DEFINED PG_VERSION)
  message(FATAL_ERROR "PG_PRERELEASE is defined but PG_VERSION is not defined. Please define both or neither.")
endif()

# Check if PG_VERSION is set, if not set, use the latest tag and distance from tag
if(NOT DEFINED PG_VERSION OR NOT DEFINED PG_PRERELEASE)
  execute_process(
    COMMAND git describe --tags --abbrev=0 --match "[0-9]*.[0-9]*.[0-9]*" --exclude "*-pre*"
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE PG_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE PG_DESCRIBED
    ERROR_QUIET
  )

  if(PG_DESCRIBED EQUAL 0)
    execute_process(
      COMMAND git rev-list --count ${PG_VERSION}..HEAD
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
      OUTPUT_VARIABLE PG_PRERELEASE
      OUTPUT_STRIP_TRAILING_WHITESPACE
    )
  else()
    # No tag reaches a shallow clone or a tree without git; the commit still tells builds apart
    execute_process(
      COMMAND git rev-parse --short=12 HEAD
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
      OUTPUT_VARIABLE PG_COMMIT
      OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE PG_PARSED
      ERROR_QUIET
    )
    if(NOT PG_PARSED EQUAL 0)
      set(PG_COMMIT "unknown")
    endif()
    set(PG_VERSION "0.0.0")
    set(PG_PRERELEASE 0)
    set(PG_BUILD "+${PG_COMMIT}")
    message(WARNING "No version tag reaches ${CMAKE_SOURCE_DIR}, so PGPatcher is built as ${PG_VERSION}${PG_BUILD}. "
                    "Fetch the tags, or set PG_VERSION and PG_PRERELEASE.")
  endif()
endif()

# Create res friendly version strings
string(REPLACE "." "," PG_VERSION_RES ${PG_VERSION})

# if prerelease is greater than 0, append -prerelease to version string
if (${PG_PRERELEASE} GREATER 0)
  set(PG_FULL_VERSION "${PG_VERSION}-pre${PG_PRERELEASE}${PG_BUILD}")
else()
  set(PG_FULL_VERSION "${PG_VERSION}${PG_BUILD}")
endif()

set(PG_VERSION_RES "${PG_VERSION_RES},${PG_PRERELEASE}")

project(${PROJECT_NAME} VERSION ${PG_VERSION})

add_compile_definitions(PG_FULL_VERSION="${PG_FULL_VERSION}")
add_compile_definitions(PG_PRERELEASE=${PG_PRERELEASE})

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

#
# Externals
#
add_subdirectory(external/nifly)

#
# Submodules
#
add_subdirectory(PGMutagen)
add_subdirectory(PGPatcher)
add_subdirectory(PGLib)
add_subdirectory(PGTools)

#
# Unit tests (run with ctest), see PGTests/CMakeLists.txt
#
include(CTest)
if(BUILD_TESTING)
  add_subdirectory(PGTests)
endif()

#
# VC Redist DLLs include in build
#
if(DEFINED ENV{VCToolsRedistDir} AND NOT "$ENV{VCToolsRedistDir}" STREQUAL "")
  file(GLOB MSVC_REDIST_DIR
    "$ENV{VCToolsRedistDir}x64/Microsoft.VC*.CRT"
  )

  add_custom_command(
    OUTPUT copy_runtime_dlls_stamp
    COMMAND ${CMAKE_COMMAND} -E copy_directory
      "${MSVC_REDIST_DIR}"
      "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND} -E touch copy_runtime_dlls_stamp
  )

  add_custom_target(copy_runtime_dlls ALL
    DEPENDS copy_runtime_dlls_stamp
  )
endif()
