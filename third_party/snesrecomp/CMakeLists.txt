cmake_minimum_required(VERSION 3.16)
project(snesrecomp C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Options
option(SNESRECOMP_BUILD_EXAMPLES "Build example programs" ON)
option(SNESRECOMP_MENU "Build the Dear ImGui menu overlay (File/Graphics/Sound/Controller/Help)" ON)

# SDL2
find_package(SDL2 REQUIRED)

# --- Dear ImGui (static lib) — only when the menu overlay is enabled ---
if(SNESRECOMP_MENU)
    set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
    add_library(imgui STATIC
        ${IMGUI_DIR}/imgui.cpp
        ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
        ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer2.cpp
    )
    target_include_directories(imgui PUBLIC ${IMGUI_DIR})
    target_link_libraries(imgui PUBLIC SDL2::SDL2)
    if(MSVC)
        target_compile_options(imgui PRIVATE /W0)
    else()
        target_compile_options(imgui PRIVATE -w)
    endif()
    set(SNESRECOMP_MENU_SRC src/menu_overlay.cpp)
else()
    set(SNESRECOMP_MENU_SRC src/menu_overlay_stub.c)
endif()

# --- In-tree native SNES hardware backend --------------------------------
# WRAM/VRAM/CGRAM/OAM, PPU compositor, DMA/HDMA, joypad/math registers,
# cartridge mapping, APU/SPC700/DSP and deterministic cycle timing are all
# implemented inside snesrecomp/src/native_hw. No emulator library is linked.
set(NATIVE_HW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/native_hw)
set(NATIVE_HW_SRC
    ${NATIVE_HW_DIR}/snes.c
    ${NATIVE_HW_DIR}/snes_other.c
    ${NATIVE_HW_DIR}/cpu_state.c
    ${NATIVE_HW_DIR}/ppu.c
    ${NATIVE_HW_DIR}/dma.c
    ${NATIVE_HW_DIR}/apu.c
    ${NATIVE_HW_DIR}/spc.c
    ${NATIVE_HW_DIR}/dsp.c
    ${NATIVE_HW_DIR}/input.c
    ${NATIVE_HW_DIR}/cart.c
    ${NATIVE_HW_DIR}/statehandler.c
    ${NATIVE_HW_DIR}/spc_dsp_wrap.cpp
    ${NATIVE_HW_DIR}/spc_dsp/SPC_DSP.cpp
)
set_source_files_properties(${NATIVE_HW_DIR}/spc_dsp/SPC_DSP.cpp PROPERTIES
    COMPILE_FLAGS "-include spc_dsp/spc_dsp_shim.h -fno-exceptions -fno-rtti")

# --- snesrecomp adapter library (static lib) ---
add_library(snesrecomp STATIC
    src/snesrecomp.c
    src/cpu.c
    src/bus.c
    src/rom_data.c
    src/func_table.c
    src/recomp_interp.c
    src/platform_sdl.c
    src/shader_gl.c
    src/launcher_screen.c
    src/input.c
    src/mp_session.c
    src/savestate.c
    src/log.c
    src/stb_impl.c
    ${NATIVE_HW_SRC}
    ${SNESRECOMP_MENU_SRC}
)
target_include_directories(snesrecomp
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${NATIVE_HW_DIR}
    PRIVATE ${NATIVE_HW_DIR}/spc_dsp
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ext
)
find_package(sdl2-ttf CONFIG QUIET)
if(NOT sdl2-ttf_FOUND)
    find_package(SDL2_ttf QUIET)
endif()

target_link_libraries(snesrecomp
    PUBLIC  SDL2::SDL2
)
if(WIN32)
    target_link_libraries(snesrecomp PUBLIC ws2_32 comdlg32)   # netplay sockets / native file dialog
endif()
if(SNESRECOMP_MENU)
    target_include_directories(snesrecomp PRIVATE ${IMGUI_DIR})
    target_link_libraries(snesrecomp PRIVATE imgui)
endif()
if(TARGET SDL2_ttf::SDL2_ttf)
    target_link_libraries(snesrecomp PUBLIC SDL2_ttf::SDL2_ttf)
    target_compile_definitions(snesrecomp PRIVATE SNESRECOMP_HAS_TTF=1)
elseif(TARGET SDL2::SDL2_ttf)
    target_link_libraries(snesrecomp PUBLIC SDL2::SDL2_ttf)
    target_compile_definitions(snesrecomp PRIVATE SNESRECOMP_HAS_TTF=1)
endif()

# --- Example: minimal recomp ---
if(SNESRECOMP_BUILD_EXAMPLES)
    add_executable(snesrecomp_minimal examples/minimal/main.c)
    target_link_libraries(snesrecomp_minimal PRIVATE snesrecomp SDL2::SDL2main)
endif()
