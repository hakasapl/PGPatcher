# Export all symbols in the DLL so we don't have to use __declspec in the code
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)

#
# Includes and Sources
#
include_directories("include")
file(GLOB_RECURSE HEADERS CONFIGURE_DEPENDS include/*.hpp)
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)
if(WIN32)
    list(FILTER SOURCES EXCLUDE REGEX "/src/platform/PlatformPosix\\.cpp$")
else()
    list(FILTER SOURCES EXCLUDE REGEX "/src/platform/PlatformWindows\\.cpp$")
endif()

#
# Library
#
set(LIBRARY_NAME "PGLib")
add_library(${LIBRARY_NAME} SHARED ${SOURCES} ${HEADERS})

#
# VCPKG Dependencies
#
find_package(spdlog REQUIRED CONFIG)
find_package(bsa REQUIRED CONFIG)
find_package(Boost REQUIRED)
find_package(directxtex REQUIRED CONFIG)
find_package(miniz REQUIRED CONFIG)
find_package(nlohmann_json REQUIRED CONFIG)
find_package(nlohmann_json_schema_validator REQUIRED)
find_package(cpptrace REQUIRED CONFIG)

if(WIN32)
    set(PLATFORM_LIBS
        uuid.lib
        kernel32.lib
        user32.lib
        comdlg32.lib
        advapi32.lib
        shell32.lib
        ole32.lib
        oleaut32.lib
        Shlwapi
    )
else()
    # The static DirectXTex is built with OpenMP and its config does not pass that on
    find_package(OpenMP REQUIRED)
    set(PLATFORM_LIBS OpenMP::OpenMP_CXX)
endif()
target_link_libraries(${LIBRARY_NAME} PUBLIC
    spdlog::spdlog
    bsa::bsa
    Boost::headers
    nifly
    miniz::miniz
    Microsoft::DirectXTex
    nlohmann_json::nlohmann_json
    nlohmann_json_schema_validator::validator
    cpptrace::cpptrace
    ${PLATFORM_LIBS}
    PGMutagenWrapper
)
target_include_directories(${LIBRARY_NAME} PUBLIC include)

# include and link mutagen wrapper output
add_dependencies(${LIBRARY_NAME} PGMutagenWrapper)

#
# Run data, read from beside the executable (PGRun)
#
add_custom_target(${LIBRARY_NAME}_data ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${CMAKE_SOURCE_DIR}/PGPatcher/assets ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/assets
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${CMAKE_SOURCE_DIR}/translations ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/translations
    VERBATIM
)
add_dependencies(${LIBRARY_NAME} ${LIBRARY_NAME}_data)
