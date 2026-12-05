cmake_minimum_required(VERSION 3.15)
project(Terrario LANGUAGES C ASM)

find_package(Gint 2.11 REQUIRED)
include(GenerateG1A)

file(GLOB game_sources CONFIGURE_DEPENDS src/*.c src/*.S)
add_executable(terrario ${game_sources})
target_include_directories(terrario PRIVATE include)
target_compile_features(terrario PRIVATE c_std_11)
target_compile_options(terrario PRIVATE
    "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wno-missing-field-initializers;-Wno-implicit-fallthrough>"
    "$<$<CONFIG:Release>:-O2>")
target_link_libraries(terrario PRIVATE Gint::Gint)

# The Windows LTO tools need an ASCII path for their shared resolution file.
# Fx Studio already places the build tree in an ASCII-compatible cache.
if(CMAKE_HOST_WIN32 AND FXSDK_NATIVE_PREFIX)
    set(link_tmp "${CMAKE_CURRENT_BINARY_DIR}/lto-tmp")
    file(MAKE_DIRECTORY "${link_tmp}")
    set_property(TARGET terrario PROPERTY C_LINKER_LAUNCHER
        "${CMAKE_COMMAND}" -E env
        "TMPDIR=${link_tmp}" "TMP=${link_tmp}" "TEMP=${link_tmp}"
        ${CMAKE_C_LINKER_LAUNCHER})
endif()

# fxconv emits linkable SuperH objects. Preserve the names referenced by the game.
function(terrario_asset path symbol mode)
    set(object "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.o")
    add_custom_command(OUTPUT "${object}"
        COMMAND "${FXCONV_COMPILER_NAME}" "${mode}" "${path}" -o "${object}"
                --fx --toolchain=sh-elf "name:${symbol}" ${ARGN}
        DEPENDS "${path}" VERBATIM)
    target_sources(terrario PRIVATE "${object}")
endfunction()

set(image_dir "${CMAKE_CURRENT_SOURCE_DIR}/assets-fx/img")
file(GLOB_RECURSE images CONFIGURE_DEPENDS RELATIVE "${image_dir}" "${image_dir}/*.png")
foreach(image IN LISTS images)
    string(REGEX REPLACE "[.]png$" "" symbol "${image}")
    string(REPLACE "/" "_" symbol "${symbol}")
    terrario_asset("${image_dir}/${image}" "img_${symbol}" --bopti-image)
endforeach()
terrario_asset("${CMAKE_CURRENT_SOURCE_DIR}/assets-fx/fonts/smalltext.png" font_smalltext -f
    charset:print grid.size:5x6 grid.padding:1 proportional:true)

generate_g1a(TARGET terrario OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Terrario.g1a"
    NAME Terrario INTERNAL "@TERRARI" ICON assets-fx/icon-fx.png)
