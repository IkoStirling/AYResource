cmake_minimum_required(VERSION 3.12)
project(AYResource
    VERSION 2.0.0
    DESCRIPTION "AYResource — asset registry / GUID / IAnimation VERSION 4 + .aytilemap loader"
)

set(MODULE_NAME AYResource)

file(GLOB_RECURSE SRC_FILES CONFIGURE_DEPENDS
    src/*.cpp
)

find_package(Stb REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

set(AYRESOURCE_IMPORT_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/AYProjectImportRecipe.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/AYImportJob.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/IAYConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/AnimationConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/AtlasConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/AudioConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/AudioContentConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/FBXConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/FBXParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/FontConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/GLTFConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/MaterialConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/MeshConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/ShaderConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/SkeletonConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/TextureCompressorSquish.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/TextureConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/TilemapConverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/VideoConverter.cpp
)
set(AYRESOURCE_COOK_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/AYCookShip.cpp
)
set(AYPROJECT_BUILD_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/AYProjectBuild.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ProjectShaderProduction.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ProjectLogiaContent.cpp
)

# The runtime build keeps the converter data contract but excludes all
# authoring implementations and heavy importer SDKs.
list(REMOVE_ITEM SRC_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ProjectShaderProductionUnavailable.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Converter/ParticleConverter.cpp
    ${AYRESOURCE_IMPORT_SOURCES}
    ${AYRESOURCE_COOK_SOURCES}
    ${AYPROJECT_BUILD_SOURCES}
)
list(APPEND SRC_FILES ${CMAKE_CURRENT_SOURCE_DIR}/src/IAYConverter.cpp)

# minimp3 (header-only) for AudioDecoder MP3 path (AYAudio design §2.3).
find_path(MINIMP3_INCLUDE_DIRS "minimp3/minimp3.h")
if(NOT MINIMP3_INCLUDE_DIRS)
    if(DEFINED ENV{VCPKG_ROOT})
        set(_ay_vcpkg_inc "$ENV{VCPKG_ROOT}/installed/x64-windows/include")
    elseif(EXISTS "${CMAKE_SOURCE_DIR}/vcpkg/installed/x64-windows/include")
        set(_ay_vcpkg_inc "${CMAKE_SOURCE_DIR}/vcpkg/installed/x64-windows/include")
    endif()
    if(_ay_vcpkg_inc AND EXISTS "${_ay_vcpkg_inc}/minimp3/minimp3.h")
        set(MINIMP3_INCLUDE_DIRS "${_ay_vcpkg_inc}")
    else()
        message(FATAL_ERROR
            "AYResource: minimp3/minimp3.h not found. "
            "Install via `vcpkg install minimp3:x64-windows`.")
    endif()
endif()

# Dev loose WAV/MP3/OGG loaders (design §4.2.1). Default ON for Debug /
# RelWithDebInfo; OFF for Release / MinSizeRel. Override: -DAY_AUDIO_LOOSE_FORMATS=ON|OFF
if(NOT DEFINED AY_AUDIO_LOOSE_FORMATS)
    set(AY_AUDIO_LOOSE_FORMATS "CONFIG" CACHE STRING
        "ON|OFF|CONFIG — allow Dev load of .wav/.mp3/.ogg without cook")
endif()

# Dev loose PNG/JPG/BMP/TGA texture loaders (dev raw-reference mode —
# ImportOptions.cookTextures=false). Default ON for Debug/RelWithDebInfo;
# OFF for Release. Gated so CookShip's extension-driven asset scan never
# collects stray dev .png into release packs. Override:
# -DAY_TEXTURE_LOOSE_FORMATS=ON|OFF
if(NOT DEFINED AY_TEXTURE_LOOSE_FORMATS)
    set(AY_TEXTURE_LOOSE_FORMATS "CONFIG" CACHE STRING
        "ON|OFF|CONFIG — allow Dev load of raw .png/.jpg/.bmp/.tga textures")
endif()

add_library(${MODULE_NAME} STATIC ${SRC_FILES})

target_include_directories(${MODULE_NAME}
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/interface>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/interface/assetsDefs>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include/assetsImpl
        ${CMAKE_CURRENT_SOURCE_DIR}/include/Converter
        ${CMAKE_CURRENT_SOURCE_DIR}/include/Loader
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${Stb_INCLUDE_DIR}
        ${MINIMP3_INCLUDE_DIRS}
)

if(AY_AUDIO_LOOSE_FORMATS STREQUAL "ON")
    target_compile_definitions(${MODULE_NAME} PUBLIC AY_AUDIO_LOOSE_FORMATS=1)
elseif(AY_AUDIO_LOOSE_FORMATS STREQUAL "OFF")
    # Explicitly disabled in all configs.
elseif(AY_AUDIO_LOOSE_FORMATS STREQUAL "CONFIG")
    target_compile_definitions(${MODULE_NAME} PUBLIC
        $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:AY_AUDIO_LOOSE_FORMATS=1>
    )
else()
    message(FATAL_ERROR "AY_AUDIO_LOOSE_FORMATS must be ON, OFF, or CONFIG (got '${AY_AUDIO_LOOSE_FORMATS}')")
endif()

if(AY_TEXTURE_LOOSE_FORMATS STREQUAL "ON")
    target_compile_definitions(${MODULE_NAME} PUBLIC AY_TEXTURE_LOOSE_FORMATS=1)
elseif(AY_TEXTURE_LOOSE_FORMATS STREQUAL "OFF")
    # Explicitly disabled in all configs.
elseif(AY_TEXTURE_LOOSE_FORMATS STREQUAL "CONFIG")
    target_compile_definitions(${MODULE_NAME} PUBLIC
        $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:AY_TEXTURE_LOOSE_FORMATS=1>
    )
else()
    message(FATAL_ERROR "AY_TEXTURE_LOOSE_FORMATS must be ON, OFF, or CONFIG (got '${AY_TEXTURE_LOOSE_FORMATS}')")
endif()

target_link_libraries(${MODULE_NAME}
    PUBLIC
        AYMath
        AYSerializer
        AYIO
        AYAssetFormat
        AYStorage
        AYTask
        AYEventSystem
    PRIVATE
        AYLog
        nlohmann_json::nlohmann_json
)

if(AY_BUILD_RESOURCE_AUTHORING)
    find_package(assimp REQUIRED)
    find_package(Freetype CONFIG REQUIRED)
    find_package(unofficial-libsquish CONFIG REQUIRED)
    find_package(basisu CONFIG REQUIRED)

    add_library(AYResourceImport STATIC ${AYRESOURCE_IMPORT_SOURCES})
    add_library(AYResource::Import ALIAS AYResourceImport)
    target_compile_definitions(AYResourceImport PRIVATE
        AY_RESOURCE_BUILD_CONVERTER_FACTORY=1
        AY_AUDIO_CONTENT_BUILTIN_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../../EngineAssets/AYAudio")
    target_include_directories(AYResourceImport PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/interface
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/assetsImpl
        ${CMAKE_CURRENT_SOURCE_DIR}/include/Converter
        ${CMAKE_CURRENT_SOURCE_DIR}/include/Loader
        ${Stb_INCLUDE_DIR}
    )
    target_link_libraries(AYResourceImport
        PUBLIC AYResource
        PRIVATE
            AYLog
            assimp::assimp
            AYCrypto
            AYString
            Freetype::Freetype
            nlohmann_json::nlohmann_json
            unofficial::libsquish::squish
            basisu::basisu_encoder
    )

    add_library(AYResourceCook STATIC ${AYRESOURCE_COOK_SOURCES})
    add_library(AYResource::Cook ALIAS AYResourceCook)
    target_include_directories(AYResourceCook PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/interface
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_link_libraries(AYResourceCook PUBLIC AYResource)

    # Project-level Build/Cook/Stage/Package orchestration. This remains an
    # authoring target so shipping runtimes do not link compiler or converter
    # control paths.
    add_library(AYProjectBuild STATIC ${AYPROJECT_BUILD_SOURCES})
    add_library(AYResource::ProjectBuild ALIAS AYProjectBuild)
    target_include_directories(AYProjectBuild PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/interface
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_link_libraries(AYProjectBuild
        PUBLIC
            AYResource
            AYResourceImport
            nlohmann_json::nlohmann_json
        PRIVATE
            AYCrypto
            AYStorage
            AYIO
    )
    if(TARGET AYProgressionJson)
        target_link_libraries(AYProjectBuild PRIVATE AYProgressionJson)
        target_compile_definitions(AYProjectBuild PRIVATE AY_RESOURCE_HAS_DIALOGUE=1)
    endif()
    if(TARGET AYShader)
        target_link_libraries(AYProjectBuild PRIVATE AYShader)
        target_compile_definitions(AYProjectBuild PRIVATE AY_RESOURCE_HAS_SHADER=1
            AY_SHADER_SHADERC_HINT="${AY_SHADER_SHADERC_PATH}"
            AY_SHADER_BGFX_COMMON_HINT="${AY_SHADER_BGFX_COMMON_DIR}"
            AY_SHADER_BGFX_SRC_HINT="${AY_SHADER_BGFX_SRC_DIR}")
        if(WIN32)
            set(AY_PRODUCTION_SHADER_PLATFORM windows CACHE STRING "Offline shader platform")
            set(AY_PRODUCTION_SHADER_PROFILE s_5_0 CACHE STRING "Offline shader profile")
        elseif(APPLE)
            set(AY_PRODUCTION_SHADER_PLATFORM osx CACHE STRING "Offline shader platform")
            set(AY_PRODUCTION_SHADER_PROFILE metal CACHE STRING "Offline shader profile")
        else()
            set(AY_PRODUCTION_SHADER_PLATFORM linux CACHE STRING "Offline shader platform")
            set(AY_PRODUCTION_SHADER_PROFILE spirv CACHE STRING "Offline shader profile")
        endif()
        target_compile_definitions(AYProjectBuild PRIVATE
            AY_PRODUCTION_SHADER_PLATFORM="${AY_PRODUCTION_SHADER_PLATFORM}"
            AY_PRODUCTION_SHADER_PROFILE="${AY_PRODUCTION_SHADER_PROFILE}")
    else()
        target_sources(AYProjectBuild PRIVATE src/ProjectShaderProductionUnavailable.cpp)
        set_source_files_properties(src/ProjectShaderProduction.cpp PROPERTIES HEADER_FILE_ONLY TRUE)
    endif()
endif()

if(BUILD_TESTING AND AY_BUILD_RESOURCE_AUTHORING)
    enable_testing()
    add_subdirectory(unittest)
    if(TARGET AYProgressionJson)
        target_compile_definitions(AYResource_Tests PRIVATE AY_RESOURCE_HAS_DIALOGUE=1)
    endif()
endif()

message(STATUS "AYResource v2.0.0 (runtime + optional import/cook targets) — see ${CMAKE_CURRENT_SOURCE_DIR}/design.md")

# Called by the composition root after AYScene is defined. Region authoring is
# optional and does not add an AYScene dependency to ordinary AYResource runtime.
function(ay_resource_add_region_authoring_integration)
    if(NOT TARGET AYProjectBuild OR NOT TARGET AYScene)
        message(FATAL_ERROR "Region authoring requires AYProjectBuild and AYScene")
    endif()
    cmake_policy(PUSH)
    cmake_policy(SET CMP0079 NEW)
    target_link_libraries(AYProjectBuild PRIVATE AYScene)
    target_compile_definitions(AYProjectBuild PRIVATE AY_RESOURCE_HAS_REGIONS=1)
    if(TARGET AYResource_Tests)
        target_link_libraries(AYResource_Tests PRIVATE AYScene)
        target_compile_definitions(AYResource_Tests PRIVATE AY_RESOURCE_HAS_REGIONS=1)
        if(TARGET AYSceneRegionResources)
            target_link_libraries(AYResource_Tests PRIVATE AYSceneRegionResources)
            target_compile_definitions(AYResource_Tests PRIVATE
                AY_RESOURCE_TEST_HAS_REGION_RESOURCES=1)
        endif()
    endif()
    cmake_policy(POP)
endfunction()
