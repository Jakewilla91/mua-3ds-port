cmake_minimum_required(VERSION 3.10)
project(mua_port C)

set(CMAKE_C_STANDARD 11)
enable_testing()

# Portable code shared by every backend.
add_library(mua_common STATIC
    src/platform/common/combiner.c
    src/platform/common/tevlower.c
    src/platform/common/tevpass.c
    src/platform/common/screencopy.c
    src/platform/common/gfxfx.c
    src/platform/common/fileutil.c
    src/platform/common/savefile.c
    src/platform/common/membudget.c
    src/platform/common/arena.c
    src/platform/common/meshutil.c
    src/platform/common/audiocommon.c
    src/platform/common/texutil.c
    src/platform/common/netpad.c
    src/net/session.c
    src/net/lockstep.c
    src/net/replay.c
    src/platform/common/vi.c
)
target_include_directories(mua_common PUBLIC include)
target_compile_options(mua_common PRIVATE -Wall -Wextra)
find_library(MATH_LIB m)
if(MATH_LIB)
    target_link_libraries(mua_common PUBLIC ${MATH_LIB})
endif()

# Host (PC) build: game logic + headless platform backend.
add_executable(mua_host
    src/main.c
    src/game/game.c
    src/game/audio_smoke.c
    src/game/gfx_probe.c
    src/game/level.c
    src/platform/host/platform_host.c
    src/platform/host/gfx_host.c src/platform/host/soft_raster.c
    src/platform/host/audio_host.c
    src/platform/host/netio_host.c
)
target_include_directories(mua_host PRIVATE src/platform/host)
target_link_libraries(mua_host PRIVATE mua_common)
target_compile_options(mua_host PRIVATE -Wall -Wextra)

# Tests
add_executable(test_combiner tests/test_combiner.c)
target_link_libraries(test_combiner PRIVATE mua_common)
add_test(NAME combiner COMMAND test_combiner)

add_executable(test_tevlower tests/test_tevlower.c)
target_link_libraries(test_tevlower PRIVATE mua_common)
add_test(NAME tevlower COMMAND test_tevlower)

add_executable(test_tevpass tests/test_tevpass.c)
target_link_libraries(test_tevpass PRIVATE mua_common)
add_test(NAME tevpass COMMAND test_tevpass)

add_executable(test_gfxfx tests/test_gfxfx.c)
target_link_libraries(test_gfxfx PRIVATE mua_common)
add_test(NAME gfxfx COMMAND test_gfxfx)

add_executable(test_fileutil tests/test_fileutil.c)
target_link_libraries(test_fileutil PRIVATE mua_common)
add_test(NAME fileutil COMMAND test_fileutil)

add_executable(test_savefile tests/test_savefile.c)
target_link_libraries(test_savefile PRIVATE mua_common)
add_test(NAME savefile COMMAND test_savefile)

add_executable(test_meshutil tests/test_meshutil.c)
target_link_libraries(test_meshutil PRIVATE mua_common)
add_test(NAME meshutil COMMAND test_meshutil)

add_executable(test_audiocommon tests/test_audiocommon.c)
target_link_libraries(test_audiocommon PRIVATE mua_common)
add_test(NAME audiocommon COMMAND test_audiocommon)

add_executable(test_audio_host tests/test_audio_host.c src/platform/host/audio_host.c)
target_include_directories(test_audio_host PRIVATE src/platform/host)
target_link_libraries(test_audio_host PRIVATE mua_common)
add_test(NAME audio_host COMMAND test_audio_host)

add_executable(test_audio_smoke tests/test_audio_smoke.c src/game/audio_smoke.c src/platform/host/audio_host.c)
target_include_directories(test_audio_smoke PRIVATE src/platform/host src/game)
target_link_libraries(test_audio_smoke PRIVATE mua_common)
add_test(NAME audio_smoke COMMAND test_audio_smoke)

add_executable(test_resources tests/test_resources.c src/game/game.c src/game/audio_smoke.c src/game/gfx_probe.c src/game/level.c
    src/platform/host/platform_host.c src/platform/host/gfx_host.c src/platform/host/soft_raster.c src/platform/host/audio_host.c
    src/platform/host/netio_host.c)
target_include_directories(test_resources PRIVATE src/platform/host src/game)
target_link_libraries(test_resources PRIVATE mua_common)
add_test(NAME resources COMMAND test_resources)

add_executable(test_screencopy tests/test_screencopy.c src/platform/host/platform_host.c src/platform/host/gfx_host.c src/platform/host/soft_raster.c
    src/platform/host/audio_host.c src/platform/host/netio_host.c)
target_include_directories(test_screencopy PRIVATE src/platform/host)
target_link_libraries(test_screencopy PRIVATE mua_common)
add_test(NAME screencopy COMMAND test_screencopy)

add_executable(test_netpad tests/test_netpad.c src/platform/host/netio_host.c)
target_link_libraries(test_netpad PRIVATE mua_common)
add_test(NAME netpad COMMAND test_netpad)

add_executable(test_membudget tests/test_membudget.c src/platform/host/gfx_host.c src/platform/host/soft_raster.c src/platform/host/audio_host.c)
target_include_directories(test_membudget PRIVATE src/platform/host)
target_link_libraries(test_membudget PRIVATE mua_common)
add_test(NAME membudget COMMAND test_membudget)

add_executable(test_netpad_lossy tests/test_netpad_lossy.c tests/netio_sim.c tests/impair.c)
target_link_libraries(test_netpad_lossy PRIVATE mua_common)
add_test(NAME netpad_lossy COMMAND test_netpad_lossy)

add_executable(test_net_session tests/test_net_session.c tests/simlink.c tests/impair.c)
target_link_libraries(test_net_session PRIVATE mua_common)
add_test(NAME net_session COMMAND test_net_session)

add_executable(test_lockstep tests/test_lockstep.c tests/simlink.c tests/impair.c)
target_link_libraries(test_lockstep PRIVATE mua_common)
add_test(NAME lockstep COMMAND test_lockstep)

add_executable(test_vi tests/test_vi.c tests/simlink.c tests/impair.c src/platform/host/netio_host.c)
target_link_libraries(test_vi PRIVATE mua_common)
add_test(NAME vi COMMAND test_vi)

add_executable(test_texutil tests/test_texutil.c)
target_link_libraries(test_texutil PRIVATE mua_common)
add_test(NAME texutil COMMAND test_texutil)

add_executable(test_golden tests/test_golden.c src/game/gfx_probe.c src/platform/host/platform_host.c
    src/platform/host/gfx_host.c src/platform/host/soft_raster.c src/platform/host/audio_host.c src/platform/host/netio_host.c)
target_include_directories(test_golden PRIVATE src/platform/host src/game)
target_compile_definitions(test_golden PRIVATE GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/golden")
target_link_libraries(test_golden PRIVATE mua_common)
add_test(NAME golden COMMAND test_golden)

add_executable(test_arena tests/test_arena.c)
target_link_libraries(test_arena PRIVATE mua_common)
add_test(NAME arena COMMAND test_arena)

add_executable(test_replay tests/test_replay.c)
target_link_libraries(test_replay PRIVATE mua_common)
add_test(NAME replay COMMAND test_replay)

add_executable(test_level tests/test_level.c src/game/level.c src/platform/host/platform_host.c src/platform/host/gfx_host.c
    src/platform/host/soft_raster.c src/platform/host/audio_host.c src/platform/host/netio_host.c)
target_include_directories(test_level PRIVATE src/platform/host src/game)
target_link_libraries(test_level PRIVATE mua_common)
add_test(NAME level COMMAND test_level)
