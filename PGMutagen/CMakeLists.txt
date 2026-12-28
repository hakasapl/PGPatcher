# Export all symbols in the DLL so we don't have to use __declspec in the code
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)

#
# Includes and Sources
#
include_directories("include")
include_directories(
    spdlog::spdlog
)
file(GLOB_RECURSE HEADERS CONFIGURE_DEPENDS include/*.hpp)
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)

#
# Library
#
set(LIBRARY_NAME "PGMutagenWrapper")
add_library(${LIBRARY_NAME} SHARED ${SOURCES} ${HEADERS})
if(MSVC)
    target_compile_options(${LIBRARY_NAME} PRIVATE /utf-8)
endif()

#
# VCPKG Dependencies
#
find_package(spdlog REQUIRED CONFIG)
find_package(flatbuffers REQUIRED)

target_link_libraries(${LIBRARY_NAME}
    PRIVATE
        flatbuffers::flatbuffers
        spdlog::spdlog
)

# Define paths
set(PGMUTAGENNE_BUILD_DIR "${CMAKE_BINARY_DIR}/PGMutagenNE")
set(PGMUTAGENNE_BIN_DIR "${PGMUTAGENNE_BUILD_DIR}/bin")
set(PGMUTAGENNE_OBJ_DIR "${PGMUTAGENNE_BUILD_DIR}/obj")
set(PGMUTAGENNE_NUGET_DIR "${PGMUTAGENNE_BUILD_DIR}/.nuget/packages")

if(WIN32)
    set(PGMUTAGEN_RID "win-x64")
    set(PGMUTAGEN_LIB "${PGMUTAGENNE_BIN_DIR}/PGMutagenNE.lib")
    set(PGMUTAGEN_DNNE_LINKER_FLAGS "")
else()
    set(PGMUTAGEN_RID "linux-x64")
    set(PGMUTAGEN_LIB "${PGMUTAGENNE_BIN_DIR}/PGMutagenNE.so")
    set(PGMUTAGEN_DNNE_LINKER_FLAGS "-Wl,-soname,PGMutagenNE.so")
    # DNNE compiles its export shim with clang unless told which compiler to use
    set(PGMUTAGEN_DNNE_COMPILER "-p:DnneCompilerCommand=${CMAKE_C_COMPILER}")
endif()

set(GENERATED_CSPROJ "${CMAKE_CURRENT_SOURCE_DIR}/PGMutagen.csproj")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/PGMutagen.csproj.in"
    "${GENERATED_CSPROJ}"
    @ONLY
)

if(WIN32)
    add_library(PGMutagen::NE UNKNOWN IMPORTED)
else()
    add_library(PGMutagen::NE SHARED IMPORTED)
    set_target_properties(PGMutagen::NE PROPERTIES IMPORTED_SONAME "PGMutagenNE.so")
endif()
set_target_properties(PGMutagen::NE PROPERTIES IMPORTED_LOCATION "${PGMUTAGEN_LIB}")
target_link_libraries(${LIBRARY_NAME}
    PUBLIC
        PGMutagen::NE
)
target_include_directories(${LIBRARY_NAME} PUBLIC include)

#
# C# Project Build
#

# Flatbuffers first
find_program(FLATC_EXECUTABLE flatc HINTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools/flatbuffers")
if(NOT FLATC_EXECUTABLE)
    message(FATAL_ERROR "flatc not found! Please install FlatBuffers compiler and add to your path.")
endif()

set(FLATBUFFERS_SCHEMA ${CMAKE_CURRENT_SOURCE_DIR}/PGMutagenBuffers.fbs)
set(GENERATED_FLATBUFFERS_HEADER ${PGMUTAGENNE_OBJ_DIR}/flatbuffers/PGMutagenBuffers_generated.h)

file(MAKE_DIRECTORY "${PGMUTAGENNE_OBJ_DIR}/flatbuffers")

execute_process(
    COMMAND ${FLATC_EXECUTABLE} --cpp --csharp
            -o "${PGMUTAGENNE_OBJ_DIR}/flatbuffers"
            ${FLATBUFFERS_SCHEMA}
    RESULT_VARIABLE _flatc_result
    OUTPUT_VARIABLE _flatc_out
    ERROR_VARIABLE _flatc_err
)

if(NOT _flatc_result EQUAL 0)
    message(FATAL_ERROR "FlatBuffers generation failed:\n${_flatc_err}")
endif()

include_directories(${PGMUTAGENNE_OBJ_DIR}/flatbuffers)

# Nuget restore during configure step
execute_process(
    COMMAND dotnet restore "${GENERATED_CSPROJ}"
        --packages "${PGMUTAGENNE_BUILD_DIR}/.nuget/packages"
        -r ${PGMUTAGEN_RID}
        /p:BaseIntermediateOutputPath="${PGMUTAGENNE_BUILD_DIR}/obj/"
        /p:BaseOutputPath="${PGMUTAGENNE_BUILD_DIR}/bin/"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    RESULT_VARIABLE _nuget_restore_result
)

if(NOT _nuget_restore_result EQUAL 0)
    message(FATAL_ERROR "NuGet restore failed for PGMutagen.csproj")
endif()

if (${CMAKE_BUILD_TYPE} STREQUAL "Release" OR ${CMAKE_BUILD_TYPE} STREQUAL "RelWithDebInfo")
    set(MSBUILD_CONFIGURATION "Release")
elseif(${CMAKE_BUILD_TYPE} STREQUAL "Debug")
    set(MSBUILD_CONFIGURATION "Debug")
else()
    set(MSBUILD_CONFIGURATION "Release")
endif()

set(CSHARP_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/PGMutagen.cs
    ${CMAKE_CURRENT_SOURCE_DIR}/PGMutagen.csproj
    ${FLATBUFFERS_SCHEMA}
)

add_custom_command(
    OUTPUT ${PGMUTAGEN_LIB}
    # OutputPath controls where DNNE emits PGMutagenNE.lib (PGMutagenNE.so outside Windows) (used by the C++ linker at build time).
    # --output (PublishDir) controls where the runtime and managed DLLs land for shipping.
    # Both point to the same directory so all artifacts end up in one place.
    COMMAND dotnet publish "${GENERATED_CSPROJ}"
        -c ${MSBUILD_CONFIGURATION}
        -r ${PGMUTAGEN_RID}
        --self-contained true
        --no-restore
        -p:Platform=x64
        ${PGMUTAGEN_DNNE_COMPILER}
        -p:OutputPath=${PGMUTAGENNE_BIN_DIR}/
        -p:BaseIntermediateOutputPath=${PGMUTAGENNE_OBJ_DIR}/
        --output ${PGMUTAGENNE_BIN_DIR}/
    DEPENDS
        ${CSHARP_SOURCES}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Building PGMutagenNE.lib (self-contained)"
)

add_custom_target(PGMutagenNE
    DEPENDS ${PGMUTAGEN_LIB}
)

add_dependencies(${LIBRARY_NAME} PGMutagenNE)

include_directories(${PGMUTAGENNE_BIN_DIR}/)

#
# C# DLLs Copy
#
add_custom_target(CopyPGMutagenDLLs ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/bin/dotnetlib"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PGMUTAGENNE_BIN_DIR}/" "${CMAKE_BINARY_DIR}/bin/dotnetlib"
    COMMENT "Copying PGMutagen DLLs to build/bin/dotnetlib"
)

add_dependencies(CopyPGMutagenDLLs PGMutagenNE)
add_dependencies(${LIBRARY_NAME} CopyPGMutagenDLLs)
