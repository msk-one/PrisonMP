cmake_minimum_required(VERSION 3.24)
# The one place the version lives: logs, the launcher and the admin panel show
# it, and a release tag has to be "v" plus this version.
project(PrisonMP VERSION 0.3.6 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

include(FetchContent)
FetchContent_Declare(enet
    GIT_REPOSITORY https://github.com/lsalzman/enet.git
    GIT_TAG 5a9c537fd464b3c6d3c55e1d3bd47588faf71b42
)
FetchContent_MakeAvailable(enet)

# Lua 5.4.9, pinned. Lua is MIT-licensed (Copyright (C) 1994-2026 Lua.org,
# PUC-Rio); the full notice is at the end of lua.h and in THIRD_PARTY_NOTICES.md.
# Only the core VM and the reviewed base/table/string/math/utf8 libraries are
# built: no interpreter, compiler, package/native-module loader, io, os,
# debug, or coroutine library.
FetchContent_Declare(lua
    GIT_REPOSITORY https://github.com/lua/lua.git
    GIT_TAG 312b9efaa1061c2c4cad08554dbc1351c3270eef
)
FetchContent_MakeAvailable(lua)

set(PRISONMP_LUA_SOURCES
    lapi.c lcode.c lctype.c ldebug.c ldo.c ldump.c lfunc.c lgc.c llex.c lmem.c lobject.c
    lopcodes.c lparser.c lstate.c lstring.c ltable.c ltm.c lundump.c lvm.c lzio.c
    lauxlib.c lbaselib.c lstrlib.c ltablib.c lmathlib.c lutf8lib.c
)
list(TRANSFORM PRISONMP_LUA_SOURCES PREPEND "${lua_SOURCE_DIR}/")
add_library(prisonmp_lua STATIC ${PRISONMP_LUA_SOURCES})
set_target_properties(prisonmp_lua PROPERTIES LINKER_LANGUAGE C)
target_include_directories(prisonmp_lua PUBLIC "${lua_SOURCE_DIR}")
if(MSVC)
    target_compile_definitions(prisonmp_lua PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# zlib 1.3.1, pinned: the stock save stream is zlib compress() output (the
# game bundles zlib 1.2.11). zlib's own CMake project is not used; the
# library sources are built directly like Lua's.
FetchContent_Declare(zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG 51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf
    SOURCE_SUBDIR prisonmp-no-cmake
)
FetchContent_MakeAvailable(zlib)

set(PRISONMP_ZLIB_SOURCES
    adler32.c compress.c crc32.c deflate.c infback.c inffast.c inflate.c inftrees.c
    trees.c uncompr.c zutil.c
)
list(TRANSFORM PRISONMP_ZLIB_SOURCES PREPEND "${zlib_SOURCE_DIR}/")
add_library(prisonmp_zlib STATIC ${PRISONMP_ZLIB_SOURCES})
target_include_directories(prisonmp_zlib PUBLIC "${zlib_SOURCE_DIR}")
if(MSVC)
    target_compile_definitions(prisonmp_zlib PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
else()
    target_compile_definitions(prisonmp_zlib PRIVATE HAVE_UNISTD_H)
endif()

add_library(prisonmp_shared STATIC
    shared/src/protocol.cpp
    shared/src/script_value.cpp
    shared/src/access_control.cpp
    shared/src/play_permissions.cpp
    shared/src/dlc.cpp
    shared/src/address_limits.cpp
    shared/src/crypto.cpp
    shared/src/config.cpp
    shared/src/session_registry.cpp
    shared/src/stock_rpc_policy.cpp
    shared/src/stock_save.cpp
    shared/src/snapshot_coordinator.cpp
    shared/src/sync_check.cpp
    shared/src/server_query.cpp
    shared/src/version_notice.cpp
    shared/src/chat.cpp
    shared/src/command_help.cpp
    shared/src/player_name.cpp
    shared/src/server_menu.cpp
    shared/src/resource_manifest.cpp
    shared/src/fuzz_corpus.cpp
    shared/src/world_directory.cpp
    shared/src/map_import.cpp
    shared/src/repeat_filter.cpp
    shared/src/mod_sync.cpp
    shared/src/workshop.cpp
    shared/src/simulator_eval.cpp
    shared/src/log_time.cpp
    shared/src/script_json.cpp
)
target_include_directories(prisonmp_shared PUBLIC shared/include)
target_compile_definitions(prisonmp_shared PUBLIC PRISONMP_VERSION="${PROJECT_VERSION}")
target_link_libraries(prisonmp_shared PRIVATE prisonmp_zlib)
if(WIN32)
    target_link_libraries(prisonmp_shared PUBLIC bcrypt winhttp)
endif()

add_library(prisonmp_resources STATIC
    resources/src/lua_runtime.cpp
    resources/src/resource_api.cpp
)
target_include_directories(prisonmp_resources PUBLIC resources/include)
target_link_libraries(prisonmp_resources PUBLIC prisonmp_shared PRIVATE prisonmp_lua)

add_library(prisonmp_client_options STATIC
    client/src/client_options.cpp
)
target_include_directories(prisonmp_client_options PUBLIC client/include)

add_library(prisonmp_game_session STATIC
    client/src/game_session.cpp
    client/src/game_snapshot.cpp
    client/src/game_interface.cpp
    client/src/game_resources.cpp
    client/src/chat_model.cpp
    client/src/ui_model.cpp
    client/src/connection_notice.cpp
    client/src/menu_model.cpp
    client/src/speed_strip.cpp
    client/src/lab_control_file.cpp
)
target_include_directories(prisonmp_game_session PUBLIC client/src)
target_link_libraries(prisonmp_game_session PUBLIC prisonmp_shared prisonmp_client_options prisonmp_resources)

add_executable(prisonmp_server server/src/main.cpp server/src/server.cpp server/src/resource_manager.cpp
    server/src/resource_starter.cpp
    server/src/operator_console.cpp server/src/world_store.cpp server/src/admin_web.cpp server/src/admin_page.cpp)
target_include_directories(prisonmp_server PRIVATE "${enet_SOURCE_DIR}/include")
target_link_libraries(prisonmp_server PRIVATE prisonmp_shared prisonmp_resources enet)

add_executable(prisonmp_world tools/world_tool.cpp)
target_link_libraries(prisonmp_world PRIVATE prisonmp_shared)

add_library(prisonmp_netem_core STATIC tools/netem/netem.cpp)
target_include_directories(prisonmp_netem_core PUBLIC tools/netem)

add_executable(prisonmp_netem tools/netem/main.cpp)
target_include_directories(prisonmp_netem PRIVATE "${enet_SOURCE_DIR}/include")
target_link_libraries(prisonmp_netem PRIVATE prisonmp_netem_core enet)

add_library(prisonmp_query_client STATIC client/src/server_query_client.cpp)
target_include_directories(prisonmp_query_client PUBLIC client/src "${enet_SOURCE_DIR}/include")
target_link_libraries(prisonmp_query_client PUBLIC prisonmp_shared enet)

add_library(prisonmp_launcher_core STATIC launcher/src/launcher_core.cpp)
target_include_directories(prisonmp_launcher_core PUBLIC launcher/src)
target_link_libraries(prisonmp_launcher_core PUBLIC prisonmp_shared)

add_library(prisonmp_launcher_app STATIC launcher/src/launcher_app.cpp)
target_link_libraries(prisonmp_launcher_app PUBLIC prisonmp_launcher_core prisonmp_query_client prisonmp_shared enet)

if(WIN32)
    add_executable(prisonmp_launcher WIN32 launcher/src/main_windows.cpp launcher/src/launcher.rc)
    target_compile_definitions(prisonmp_launcher PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_link_libraries(prisonmp_launcher PRIVATE prisonmp_launcher_app advapi32 shell32 ole32 user32 gdi32 comctl32 winhttp)
else()
    add_executable(prisonmp_launcher launcher/src/main_linux.cpp)
    target_link_libraries(prisonmp_launcher PRIVATE prisonmp_launcher_app)
    set_target_properties(prisonmp_launcher PROPERTIES OUTPUT_NAME "prisonmp-launcher")
endif()

add_executable(prisonmp_connector client/src/main.cpp)
target_compile_definitions(prisonmp_connector PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(prisonmp_connector PRIVATE "${enet_SOURCE_DIR}/include")
target_link_libraries(prisonmp_connector PRIVATE prisonmp_shared prisonmp_client_options prisonmp_game_session prisonmp_query_client enet)

if(WIN32)
    FetchContent_Declare(minhook
        GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
        GIT_TAG 8af6b4acae5a9388fd742b56fa79ece89d96f823
    )
    FetchContent_MakeAvailable(minhook)

    add_library(prisonmp_game_proxy SHARED client/src/game_proxy.cpp client/src/chat_overlay.cpp client/src/game_mods.cpp
        client/src/game_lua.cpp client/src/gl_layer.cpp client/src/ui_overlay.cpp client/src/lab_control.cpp
        client/src/game_view.cpp client/src/game_watch.cpp client/src/game_research.cpp client/src/game_orders.cpp client/src/game_menu.cpp client/src/nui_bridge.cpp)
    target_compile_definitions(prisonmp_game_proxy PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(prisonmp_game_proxy PRIVATE "${enet_SOURCE_DIR}/include")
    target_link_libraries(prisonmp_game_proxy PRIVATE prisonmp_shared prisonmp_client_options prisonmp_game_session prisonmp_resources prisonmp_zlib enet minhook bcrypt opengl32 shell32 ole32)
    set_target_properties(prisonmp_game_proxy PROPERTIES
        OUTPUT_NAME "pops_api"
        PREFIX ""
        SUFFIX ".dll"
    )

    # Developer tool: the chat overlay over a stand-in window, no game needed.
    add_executable(prisonmp_chat_overlay_demo tools/chat_overlay_demo.cpp client/src/chat_overlay.cpp
        client/src/gl_layer.cpp)
    target_compile_definitions(prisonmp_chat_overlay_demo PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_link_libraries(prisonmp_chat_overlay_demo PRIVATE prisonmp_game_session user32 gdi32 opengl32)
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(prisonmp_tests
        tests/test_main.cpp
        tests/test_support.cpp
        tests/test_crypto.cpp
        tests/test_config.cpp
        tests/test_address_limits.cpp
        tests/test_log_time.cpp
        tests/test_version.cpp
        tests/test_protocol.cpp
        tests/test_protocol_fuzz.cpp
        tests/test_netem.cpp
        tests/test_session_registry.cpp
        tests/test_sync_check.cpp
        tests/test_server_query.cpp
        tests/test_chat.cpp
        tests/test_player_name.cpp
        tests/test_chat_model.cpp
        tests/test_ui_model.cpp
        tests/test_server_menu.cpp
        tests/test_speed_strip.cpp
        tests/test_lab_control_file.cpp
        tests/test_launcher_core.cpp
        tests/test_connection_notice.cpp
        tests/test_game_session.cpp
        tests/test_game_interface.cpp
        tests/test_game_snapshot.cpp
        tests/test_stock_save.cpp
        tests/test_world_directory.cpp
        tests/test_world_store.cpp
        tests/test_map_import.cpp
        tests/test_repeat_filter.cpp
        tests/test_snapshot_coordinator.cpp
        tests/test_resource_manifest.cpp
        tests/test_lua_runtime.cpp
        tests/test_world_natives.cpp
        tests/test_world_events.cpp
        tests/test_game_lua_sandbox.cpp
        tests/test_launcher_uninstall.cpp
        tests/test_launcher_version.cpp
        tests/test_collect_logs.cpp
        tests/test_package_config.cpp
        tests/test_resource_api.cpp
        tests/test_script_events.cpp
        tests/test_mod_sync.cpp
        tests/test_workshop.cpp
        tests/test_resource_host.cpp
        tests/test_resource_kit.cpp
        tests/test_access_control.cpp
        tests/test_play_permissions.cpp
        tests/test_dlc.cpp
        tests/test_script_json.cpp
        server/src/resource_manager.cpp
        server/src/resource_starter.cpp
        server/src/operator_console.cpp
        tests/test_command_help.cpp
        server/src/world_store.cpp
        server/src/admin_web.cpp
        server/src/admin_page.cpp
        tests/test_admin_web.cpp
    )
    target_include_directories(prisonmp_tests PRIVATE tests server/src "${enet_SOURCE_DIR}/include")
    target_link_libraries(prisonmp_tests PRIVATE prisonmp_shared prisonmp_client_options prisonmp_game_session prisonmp_resources prisonmp_netem_core prisonmp_launcher_core prisonmp_launcher_app prisonmp_zlib prisonmp_lua enet)
    target_compile_definitions(prisonmp_tests PRIVATE PRISONMP_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
    if(MSVC)
        target_compile_options(prisonmp_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(prisonmp_tests PRIVATE -Wall -Wextra -Werror)
    endif()
    add_test(NAME prisonmp_unit COMMAND prisonmp_tests)
endif()

# The integration suites drive the server and connector as child processes
# through Win32, so they build on Windows only.
if(BUILD_TESTING AND WIN32)
    add_executable(prisonmp_integration
        tests/integration_main.cpp
        tests/test_support.cpp
        tests/integration_support.cpp
        tests/test_session_transport.cpp
        tests/test_snapshot_transport.cpp
        tests/test_resource_delivery.cpp
        tests/test_resource_lifecycle.cpp
        tests/test_mod_delivery.cpp
        tests/test_soak.cpp
    )
    target_include_directories(prisonmp_integration PRIVATE tests)
    target_compile_definitions(prisonmp_integration PRIVATE PRISONMP_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(prisonmp_integration PRIVATE prisonmp_shared prisonmp_client_options prisonmp_resources prisonmp_zlib)
    if(MSVC)
        target_compile_options(prisonmp_integration PRIVATE /W4 /WX)
    else()
        target_compile_options(prisonmp_integration PRIVATE -Wall -Wextra -Werror)
    endif()
    # Suites listen on fixed local ports; RESOURCE_LOCK keeps suites that
    # share a port apart under ctest -j. The slow label (snapshot transport
    # and soak) is left out of the everyday pass: ctest -LE slow -j 6.
    # The session transport scenarios run as four shards on ports 27181-27184;
    # shard 2 holds the server listing scenario (master 27163, query 27164).
    foreach(shard 1 2 3 4)
        math(EXPR port "27180 + ${shard}")
        set(locks "port${port}")
        if(shard EQUAL 2)
            list(APPEND locks port27163 port27164)
        endif()
        add_test(NAME prisonmp_session_integration_${shard}
                 COMMAND prisonmp_integration session_transport_shard_${shard})
        set_tests_properties(prisonmp_session_integration_${shard} PROPERTIES TIMEOUT 420 LABELS integration
                             RESOURCE_LOCK "${locks}")
    endforeach()
    # The snapshot transport scenarios run as four shards on ports 27171-27174.
    foreach(shard 1 2 3 4)
        math(EXPR port "27170 + ${shard}")
        add_test(NAME prisonmp_snapshot_integration_${shard}
                 COMMAND prisonmp_integration snapshot_transport_shard_${shard})
        set_tests_properties(prisonmp_snapshot_integration_${shard} PROPERTIES TIMEOUT 900
                             LABELS "integration;slow" RESOURCE_LOCK port${port})
    endforeach()
    add_test(NAME prisonmp_resource_integration COMMAND prisonmp_integration resource_delivery_suite)
    set_tests_properties(prisonmp_resource_integration PROPERTIES TIMEOUT 300 LABELS integration
                         RESOURCE_LOCK port27152)
    add_test(NAME prisonmp_lifecycle_integration COMMAND prisonmp_integration resource_lifecycle_suite)
    set_tests_properties(prisonmp_lifecycle_integration PROPERTIES TIMEOUT 300 LABELS integration
                         RESOURCE_LOCK port27153)
    add_test(NAME prisonmp_scripting_integration COMMAND prisonmp_integration scripting_suite)
    set_tests_properties(prisonmp_scripting_integration PROPERTIES TIMEOUT 300 LABELS integration
                         RESOURCE_LOCK port27155)
    add_test(NAME prisonmp_mod_integration COMMAND prisonmp_integration mod_delivery_suite)
    set_tests_properties(prisonmp_mod_integration PROPERTIES TIMEOUT 300 LABELS integration
                         RESOURCE_LOCK port27154)
    add_test(NAME prisonmp_soak_integration COMMAND prisonmp_integration soak_suite)
    set_tests_properties(prisonmp_soak_integration PROPERTIES TIMEOUT 1200 LABELS "integration;slow"
                         RESOURCE_LOCK "port27151;port27152")
endif()

if(MSVC)
    target_compile_options(prisonmp_shared PRIVATE /W4 /WX)
    target_compile_options(prisonmp_resources PRIVATE /W4 /WX)
    target_compile_options(prisonmp_client_options PRIVATE /W4 /WX)
    target_compile_options(prisonmp_game_session PRIVATE /W4 /WX)
    target_compile_options(prisonmp_server PRIVATE /W4 /WX)
    target_compile_options(prisonmp_connector PRIVATE /W4 /WX)
    target_compile_options(prisonmp_launcher_core PRIVATE /W4 /WX)
    target_compile_options(prisonmp_launcher_app PRIVATE /W4 /WX)
    target_compile_options(prisonmp_launcher PRIVATE /W4 /WX)
    target_compile_options(prisonmp_netem_core PRIVATE /W4 /WX)
    target_compile_options(prisonmp_world PRIVATE /W4 /WX)
    target_compile_options(prisonmp_netem PRIVATE /W4 /WX)
    target_compile_options(prisonmp_game_proxy PRIVATE /W4 /WX)
    target_compile_options(prisonmp_chat_overlay_demo PRIVATE /W4 /WX)
else()
    target_compile_options(prisonmp_shared PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_resources PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_client_options PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_game_session PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_server PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_connector PRIVATE -Wall -Wextra -Werror)
    # GCC 13 at -O3 reports a false -Wnonnull inside std::vector assignment
    # from brace lists after inlining; keep it visible but not fatal.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(prisonmp_connector PRIVATE -Wno-error=nonnull)
    endif()
    target_compile_options(prisonmp_launcher_core PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_launcher_app PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_launcher PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_netem_core PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_world PRIVATE -Wall -Wextra -Werror)
    target_compile_options(prisonmp_netem PRIVATE -Wall -Wextra -Werror)
endif()

set(PRISONMP_CEF_ROOT "" CACHE PATH "CEF binary distribution for the NUI host (optional)")
if(WIN32 AND PRISONMP_CEF_ROOT)
    add_subdirectory(nui)
endif()
