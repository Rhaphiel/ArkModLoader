cmake_minimum_required(VERSION 3.22)
project(ArkModLoader VERSION 3.2.0 LANGUAGES C CXX)
set(ARK_LOADER_VERSION_STRING "${PROJECT_VERSION}-beta")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ARK_BUILD_TESTS "Build host unit tests" ON)
option(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH "Enable developer-only mobile text patch fallback" OFF)
if(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH)
    add_compile_definitions(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH=1)
endif()
option(ARK_BUILD_ARM64_EXEC_TEST "Build standalone AArch64 trampoline execution smoke test (M8.12)" OFF)
option(ARK_EXT_PRESENTATION "Build first-party Live Art, Partners, Story/VN and World" ON)
option(ARK_EXT_PLAY "Build first-party Modes and Replay" ON)
option(ARK_EXT_OPS "Build first-party Diagnostics and Community Self-Updater" ON)
option(ARK_MONOLITHIC_BUNDLE "Statically bundle selected first-party extensions into the loader" OFF)
option(ARK_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer on Clang/GCC host builds" OFF)
option(ARK_ENABLE_TSAN "Enable ThreadSanitizer on Clang/GCC host builds" OFF)
option(ARK_BUILD_FUZZERS "Build Clang libFuzzer targets for untrusted input parsers (ASan + UBSan)" OFF)
if(ARK_ENABLE_TSAN AND (ARK_ENABLE_SANITIZERS OR ARK_BUILD_FUZZERS))
    message(FATAL_ERROR "ThreadSanitizer requires its own build")
endif()

function(ark_apply_sanitizers target)
    if ((ARK_ENABLE_SANITIZERS OR ARK_BUILD_FUZZERS) AND NOT MSVC AND NOT ANDROID AND NOT IOS)
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined
            -fno-omit-frame-pointer
            -fno-optimize-sibling-calls
        )
        if (ARK_BUILD_FUZZERS)
            target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link)
        endif()
        target_link_options(${target} PUBLIC -fsanitize=address,undefined)
    elseif(ARK_ENABLE_TSAN AND NOT MSVC AND NOT ANDROID AND NOT IOS)
        target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
        target_link_options(${target} PUBLIC -fsanitize=thread)
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Third-Party: Official Lua 5.4.7 Pure ANSI C Bytecode Interpreter (W^X / iOS safe)
# -----------------------------------------------------------------------------
set(LUA54_SOURCES
    third_party/lua54/lapi.c
    third_party/lua54/lauxlib.c
    third_party/lua54/lbaselib.c
    third_party/lua54/lcode.c
    third_party/lua54/lcorolib.c
    third_party/lua54/lctype.c
    third_party/lua54/ldblib.c
    third_party/lua54/ldebug.c
    third_party/lua54/ldo.c
    third_party/lua54/ldump.c
    third_party/lua54/lfunc.c
    third_party/lua54/lgc.c
    third_party/lua54/linit.c
    third_party/lua54/liolib.c
    third_party/lua54/llex.c
    third_party/lua54/lmathlib.c
    third_party/lua54/lmem.c
    third_party/lua54/loadlib.c
    third_party/lua54/lobject.c
    third_party/lua54/lopcodes.c
    third_party/lua54/loslib.c
    third_party/lua54/lparser.c
    third_party/lua54/lstate.c
    third_party/lua54/lstring.c
    third_party/lua54/lstrlib.c
    third_party/lua54/ltable.c
    third_party/lua54/ltablib.c
    third_party/lua54/ltm.c
    third_party/lua54/lundump.c
    third_party/lua54/lutf8lib.c
    third_party/lua54/lvm.c
    third_party/lua54/lzio.c
)

add_library(lua54 STATIC ${LUA54_SOURCES})
target_include_directories(lua54 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua54)
if (IOS)
    target_compile_definitions(lua54 PRIVATE LUA_USE_IOS)
endif()
if (MSVC)
    target_compile_options(lua54 PRIVATE /W0)
else()
    target_compile_options(lua54 PRIVATE -w -fPIC)
    if ((ARK_ENABLE_SANITIZERS OR ARK_BUILD_FUZZERS) AND NOT ANDROID AND NOT IOS)
        target_compile_options(lua54 PRIVATE -fsanitize=address -fno-omit-frame-pointer)
        target_link_options(lua54 PUBLIC -fsanitize=address)
    endif()
endif()

# -----------------------------------------------------------------------------
# Audited Trust-Chain Third-Party Libraries (M9.9: Monocypher 4.0.3 & miniz 3.1.2)
# -----------------------------------------------------------------------------
add_library(ark_monocypher STATIC
    third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.c
)
target_include_directories(ark_monocypher SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher)
if (MSVC)
    target_compile_options(ark_monocypher PRIVATE /W0)
else()
    target_compile_options(ark_monocypher PRIVATE -w -fPIC -fvisibility=hidden)
    if ((ARK_ENABLE_SANITIZERS OR ARK_BUILD_FUZZERS) AND NOT ANDROID AND NOT IOS)
        target_compile_options(ark_monocypher PRIVATE -fsanitize=address -fno-omit-frame-pointer)
        target_link_options(ark_monocypher PUBLIC -fsanitize=address)
    endif()
endif()

add_library(ark_miniz STATIC
    third_party/miniz/miniz.c
)
target_include_directories(ark_miniz SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz)
# Keep miniz strictly ISO C11 across glibc/Apple/NDK/MSVC: SecureZipExtractor uses
# custom streaming callbacks and memory buffers, never miniz stdio/utime/ftello/fseeko.
target_compile_definitions(ark_miniz PUBLIC
    MINIZ_NO_STDIO
    MINIZ_NO_ZLIB_COMPATIBLE_NAMES
)
if (MSVC)
    target_compile_options(ark_miniz PRIVATE /W0)
else()
    target_compile_options(ark_miniz PRIVATE -w -fPIC -fvisibility=hidden)
    if ((ARK_ENABLE_SANITIZERS OR ARK_BUILD_FUZZERS) AND NOT ANDROID AND NOT IOS)
        target_compile_options(ark_miniz PRIVATE -fsanitize=address -fno-omit-frame-pointer)
        target_link_options(ark_miniz PUBLIC -fsanitize=address)
    endif()
endif()

# -----------------------------------------------------------------------------
# Embedded Runtime Binding Profiles (`bindings/profiles/*.profile.json` -> header)
# -----------------------------------------------------------------------------
find_package(Python3 COMPONENTS Interpreter REQUIRED)
file(GLOB ARK_BINDING_PROFILE_FILES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/bindings/profiles/*.profile.json
)
set(ARK_BINDING_PROFILES_HEADER ${CMAKE_CURRENT_BINARY_DIR}/generated/default_binding_profiles.hpp)
add_custom_command(
    OUTPUT ${ARK_BINDING_PROFILES_HEADER}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_binding_profile.py
            --pack-header ${ARK_BINDING_PROFILES_HEADER}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_binding_profile.py ${ARK_BINDING_PROFILE_FILES}
            ${CMAKE_CURRENT_SOURCE_DIR}/bindings/game/targets.hpp
            ${CMAKE_CURRENT_SOURCE_DIR}/bindings/cocos312/node_abi.hpp
    COMMENT "Packing embedded runtime binding profiles into default_binding_profiles.hpp"
    VERBATIM
)
add_custom_target(ark_binding_profiles_bundle DEPENDS ${ARK_BINDING_PROFILES_HEADER})

# -----------------------------------------------------------------------------
# Pure Policy-Free Core Primitives (`ark_fabric`: ZERO game bindings/profiles, ZERO loader policy)
# -----------------------------------------------------------------------------
add_library(ark_fabric STATIC
    core/src/arm64_trampoline.cpp
    core/src/binding_profile.cpp
    core/src/c_abi_verify.c
    core/src/crash_breadcrumb.cpp
    core/src/crypto.cpp
    core/src/shadow_vtable_manager.cpp
    core/src/vcall_dispatcher.cpp
    core/src/manifest.cpp
    core/src/mod_bus.cpp
    core/src/native_hook_registry.cpp
    core/src/rtti_resolver.cpp
    core/src/signature_resolver.cpp
    core/src/trace_marker.cpp
    core/src/vfs.cpp
)

if(ANDROID OR IOS)
    enable_language(ASM)
    target_sources(ark_fabric PRIVATE core/src/arm64_vcall_thunk.S)
endif()

target_include_directories(ark_fabric
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/core/include
        ${CMAKE_CURRENT_SOURCE_DIR}/sdk/c_api
)

target_compile_definitions(ark_fabric
    PUBLIC
        ARK_LOADER_VERSION="${ARK_LOADER_VERSION_STRING}"
)
target_link_libraries(ark_fabric PRIVATE ark_monocypher)
if (MSVC)
    target_compile_options(ark_fabric PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(ark_fabric PRIVATE -Wall -Wextra -Wpedantic -fPIC)
endif()
ark_apply_sanitizers(ark_fabric)

# -----------------------------------------------------------------------------
# Core Loader Orchestration & Policy (`ark_loader`: ArkLoader + 4 components, ZERO embedded profiles)
# -----------------------------------------------------------------------------
add_library(ark_loader STATIC
    core/loader/src/code_patch_service.cpp
    core/loader/src/host_api_exporter.cpp
    core/loader/src/loader.cpp
    core/loader/src/native_mod_context_registry.cpp
    core/loader/src/scene_handle_table.cpp
)

target_include_directories(ark_loader
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/core/loader/include
)
target_link_libraries(ark_loader PUBLIC ark_fabric)
if (MSVC)
    target_compile_options(ark_loader PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(ark_loader PRIVATE -Wall -Wextra -Wpedantic -fPIC)
endif()
ark_apply_sanitizers(ark_loader)

# -----------------------------------------------------------------------------
# Arcaea Version-Adaptation Layer (sole target owning bindings/ sources, root & embedded profiles)
# -----------------------------------------------------------------------------
add_library(ark_arcaea_bindings STATIC
    bindings/game/arctap_entry.cpp
    bindings/game/catalog_tree_adapter.cpp
    bindings/game/embedded_profile_source.cpp
    bindings/game/platform_bindings.cpp
    bindings/generated/resolved_bindings.generated.cpp
    bindings/cocos312/game_string.cpp
)

add_dependencies(ark_arcaea_bindings ark_binding_profiles_bundle)

target_include_directories(ark_arcaea_bindings
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/bindings
    PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_link_libraries(ark_arcaea_bindings PUBLIC ark_fabric)
if (MSVC)
    target_compile_options(ark_arcaea_bindings PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(ark_arcaea_bindings PRIVATE -Wall -Wextra -Wpedantic -fPIC)
endif()
ark_apply_sanitizers(ark_arcaea_bindings)

# -----------------------------------------------------------------------------
# Keep the large font translation unit independent of Lua/UI edits.
# -----------------------------------------------------------------------------
set(ARK_BUILTIN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/mods_builtin")
file(GLOB_RECURSE ARK_BUILTIN_FILES CONFIGURE_DEPENDS "${ARK_BUILTIN_ROOT}/*")
file(GLOB_RECURSE ARK_BUILTIN_FONTS CONFIGURE_DEPENDS "${ARK_BUILTIN_ROOT}/ark.mod_manager/assets/Fonts/*")
if (ARK_BUILTIN_FONTS)
    list(REMOVE_ITEM ARK_BUILTIN_FILES ${ARK_BUILTIN_FONTS})
endif()

function(ark_pack_builtin_group group output)
    # The list is also a dependency so removing the last file regenerates an empty group.
    set(manifest "${CMAKE_CURRENT_BINARY_DIR}/generated/${group}.txt")
    list(JOIN ARGN "\n" paths)
    file(CONFIGURE OUTPUT "${manifest}" CONTENT "@paths@" @ONLY)
    add_custom_command(
        OUTPUT "${output}"
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_builtin_mods.py
                --src "${ARK_BUILTIN_ROOT}" --files "${manifest}" --group "${group}" --out-cpp "${output}"
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_builtin_mods.py "${manifest}" ${ARGN}
        COMMENT "Packing ${group} for the built-in mod manager"
        VERBATIM
    )
endfunction()

set(ARK_BUILTIN_BUNDLE_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_mod_files.cpp")
set(ARK_BUILTIN_FONT_BLOB_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_font_blob.cpp")
ark_pack_builtin_group(files "${ARK_BUILTIN_BUNDLE_CPP}" ${ARK_BUILTIN_FILES})
ark_pack_builtin_group(fonts "${ARK_BUILTIN_FONT_BLOB_CPP}" ${ARK_BUILTIN_FONTS})
add_custom_target(ark_builtin_mods_bundle DEPENDS ${ARK_BUILTIN_BUNDLE_CPP} ${ARK_BUILTIN_FONT_BLOB_CPP})

# -----------------------------------------------------------------------------
# Embedded Read-Only Lua Standard Library (`runtime/lua_stdlib/*.lua` -> C++ bundle)
# -----------------------------------------------------------------------------
file(GLOB_RECURSE ARK_LUA_STDLIB_FILES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/lua_stdlib/*.lua
)
set(ARK_LUA_STDLIB_BUNDLE_HEADER ${CMAKE_CURRENT_BINARY_DIR}/generated/lua_stdlib_bundle.hpp)
set(ARK_LUA_STDLIB_BUNDLE_CPP ${CMAKE_CURRENT_BINARY_DIR}/generated/lua_stdlib_bundle.cpp)
add_custom_command(
    OUTPUT ${ARK_LUA_STDLIB_BUNDLE_HEADER} ${ARK_LUA_STDLIB_BUNDLE_CPP}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_lua_stdlib.py
            --src ${CMAKE_CURRENT_SOURCE_DIR}/runtime/lua_stdlib
            --out ${ARK_LUA_STDLIB_BUNDLE_HEADER}
            --out-cpp ${ARK_LUA_STDLIB_BUNDLE_CPP}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_lua_stdlib.py ${ARK_LUA_STDLIB_FILES}
    COMMENT "Packing embedded ark_stdlib Lua modules into lua_stdlib_bundle.{hpp,cpp}"
    VERBATIM
)
add_custom_target(ark_lua_stdlib_bundle DEPENDS ${ARK_LUA_STDLIB_BUNDLE_HEADER} ${ARK_LUA_STDLIB_BUNDLE_CPP})

# -----------------------------------------------------------------------------
# First-Party Extension Manifest v3 Bundle (`extensions/*/mod.json` -> header, M10.3)
# -----------------------------------------------------------------------------
file(GLOB ARK_FIRST_PARTY_EXT_MANIFESTS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/extensions/*/mod.json
)
set(ARK_FIRST_PARTY_EXT_MANIFESTS_HEADER ${CMAKE_CURRENT_BINARY_DIR}/generated/first_party_extension_manifests.hpp)
add_custom_command(
    OUTPUT ${ARK_FIRST_PARTY_EXT_MANIFESTS_HEADER}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_extension_manifests.py
            --src ${CMAKE_CURRENT_SOURCE_DIR}/extensions
            --out ${ARK_FIRST_PARTY_EXT_MANIFESTS_HEADER}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_extension_manifests.py ${ARK_FIRST_PARTY_EXT_MANIFESTS}
    COMMENT "Packing first-party extension Manifest v3 files into first_party_extension_manifests.hpp"
    VERBATIM
)
add_custom_target(ark_first_party_extension_manifests DEPENDS ${ARK_FIRST_PARTY_EXT_MANIFESTS_HEADER})

# -----------------------------------------------------------------------------
# Cross-Platform Runtime Modules (M8.2: Build-Graph Enforced Module DAG)
# -----------------------------------------------------------------------------
add_subdirectory(cmake/wasm)
include(cmake/runtime_modules.cmake)

# -----------------------------------------------------------------------------
# Header-Only C++20 Native Extension SDK (`ark_sdk_cpp`, ADR-005)
# Exposes strictly `sdk/cpp/` and `sdk/c_api/` only (zero core/runtime/bindings).
# -----------------------------------------------------------------------------
add_subdirectory(sdk/cpp)

# -----------------------------------------------------------------------------
# Android Platform Target -> libarkloader.so (arm64-v8a, 16KB page aligned)
# -----------------------------------------------------------------------------
if (ANDROID)
    add_library(arkloader SHARED
        platforms/android/android_hal.cpp
        platforms/android/android_http.cpp
        platforms/android/android_jni_entrypoint.cpp
        platforms/android/android_native_plugins.cpp
        platforms/android/android_platform_bridge_jni.cpp
        platforms/android/android_webview_jni.cpp
        platforms/android/android_runtime_config.cpp
        platforms/android/bootstrap.cpp
    )
    target_link_libraries(arkloader PRIVATE
        ark_runtime
        ark_loader
        ark_data
        ark_mod_net
        ark_mod_platform_bridge
        ark_mod_webview
        log
        dl
    )
    target_compile_options(arkloader PRIVATE -fvisibility=hidden -Wall -Wextra)
    # Android 15+ 16KB page alignment compatibility & zero internal symbol leaks
    target_link_options(arkloader PRIVATE -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL)

    add_library(ark_native_tilted_lanes_mod SHARED EXCLUDE_FROM_ALL
        tests/fixtures/native_tilted_lanes_mod/plugin.cpp)
    target_link_libraries(ark_native_tilted_lanes_mod PRIVATE ark_sdk_cpp)
    target_compile_options(ark_native_tilted_lanes_mod PRIVATE -fvisibility=hidden -Wall -Wextra)
    target_link_options(ark_native_tilted_lanes_mod PRIVATE -Wl,-z,max-page-size=16384)
endif()

# -----------------------------------------------------------------------------
# First-Party C-ABI Extensions (ZERO kernel/core/bindings headers)
# Compiled strictly against `ark_sdk_cpp` (`sdk/cpp/` + `sdk/c_api/`) ONLY on ALL platforms.
# -----------------------------------------------------------------------------
function(ark_configure_extension_target target)
    target_link_libraries(${target} PRIVATE ark_sdk_cpp)
    target_compile_definitions(${target} PRIVATE ARK_LOADER_VERSION="${ARK_LOADER_VERSION_STRING}")
    if (MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -fvisibility=hidden -Wall -Wextra -Wpedantic)
    endif()
    ark_apply_sanitizers(${target})
endfunction()

# Host tests retain the standalone libraries so both C-ABI loading paths can be tested.
set(ARK_HOST_EXTENSION_TESTS OFF)
if (ARK_BUILD_TESTS AND NOT ANDROID AND NOT IOS)
    set(ARK_HOST_EXTENSION_TESTS ON)
endif()

function(ark_add_standalone_extension target output_name extension_id group_enabled)
    if (NOT ARK_MONOLITHIC_BUNDLE OR ARK_HOST_EXTENSION_TESTS)
        add_library(${target} SHARED ${ARGN})
        set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output_name}")
        ark_configure_extension_target(${target})
        if (ANDROID)
            target_link_options(${target} PRIVATE -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL)
        elseif (IOS)
            set_target_properties(${target} PROPERTIES
                MACOSX_RPATH ON
                INSTALL_NAME_DIR "@rpath"
                BUILD_WITH_INSTALL_NAME_DIR ON
            )
            target_link_options(${target} PRIVATE
                -Wl,-dead_strip
                -Wl,-exported_symbol,_ark_mod_min_api_version
                -Wl,-exported_symbol,_ark_mod_init
                -Wl,-exported_symbol,_ark_mod_shutdown
            )
        endif()
    endif()

    if (ARK_MONOLITHIC_BUNDLE AND group_enabled)
        set(bundle_target ${target}_bundled)
        add_library(${bundle_target} STATIC ${ARGN})
        set_target_properties(${bundle_target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
        ark_configure_extension_target(${bundle_target})
        target_compile_definitions(${bundle_target} PRIVATE
            ark_mod_min_api_version=ark_ext_${extension_id}_min_api_version
            ark_mod_init=ark_ext_${extension_id}_init
            ark_mod_shutdown=ark_ext_${extension_id}_shutdown
        )
        target_link_libraries(ark_runtime PRIVATE ${bundle_target})
        set_property(GLOBAL APPEND PROPERTY ARK_BUNDLED_EXTENSION_IDS "${extension_id}")
    endif()
endfunction()

if (IOS AND DEFINED ARK_IOS_CROSS_LD64_RULE)
    set(CMAKE_C_CREATE_SHARED_LIBRARY "${ARK_IOS_CROSS_LD64_RULE}")
    set(CMAKE_CXX_CREATE_SHARED_LIBRARY "${ARK_IOS_CROSS_LD64_RULE}")
endif()

if (((ANDROID OR IOS OR ARK_MONOLITHIC_BUNDLE) AND ARK_EXT_PRESENTATION) OR ARK_HOST_EXTENSION_TESTS)
    ark_add_standalone_extension(ark_ext_live_art_plugin ark_live_art_ext live_art ${ARK_EXT_PRESENTATION}
        extensions/live_art/plugin.cpp
        extensions/live_art/flipbook_runtime.cpp
        extensions/live_art/sprite3d_runtime.cpp
        extensions/live_art/live_art_lua_bridge.cpp
    )
    ark_add_standalone_extension(ark_ext_world_plugin ark_world_ext world ${ARK_EXT_PRESENTATION}
        extensions/world/plugin.cpp
        extensions/world/world_lua_bridge.cpp
    )
    ark_add_standalone_extension(ark_ext_partners_plugin ark_partners_ext partners ${ARK_EXT_PRESENTATION}
        extensions/partners/plugin.cpp
        extensions/partners/partners_lua_bridge.cpp
    )
    ark_add_standalone_extension(ark_ext_story_plugin ark_story_ext story ${ARK_EXT_PRESENTATION}
        extensions/story/plugin.cpp
        extensions/story/vn_script_hooks.cpp
        extensions/story/story_graph_service.cpp
        extensions/story/story_native_extensions.cpp
        extensions/story/story_lua_bridge.cpp
    )
endif()

if (((ANDROID OR IOS OR ARK_MONOLITHIC_BUNDLE) AND ARK_EXT_PLAY) OR ARK_HOST_EXTENSION_TESTS)
    ark_add_standalone_extension(ark_ext_modes_plugin ark_modes_ext modes ${ARK_EXT_PLAY}
        extensions/modes/plugin.cpp
        extensions/modes/modifiers.cpp
        extensions/modes/modifiers_aff.cpp
        extensions/modes/course_engine.cpp
        extensions/modes/modes_lua_bridge.cpp
    )
    ark_add_standalone_extension(ark_ext_replay_plugin ark_replay_ext replay ${ARK_EXT_PLAY}
        extensions/replay/plugin.cpp
        extensions/replay/replay_codec.cpp
        extensions/replay/replay_engine.cpp
        extensions/replay/replay_settings_ui.cpp
        extensions/replay/replay_lua_bridge.cpp
    )
endif()

if (((ANDROID OR IOS OR ARK_MONOLITHIC_BUNDLE) AND ARK_EXT_OPS) OR ARK_HOST_EXTENSION_TESTS)
    ark_add_standalone_extension(ark_ext_diagnostics_plugin ark_diagnostics_ext diagnostics ${ARK_EXT_OPS}
        extensions/diagnostics/plugin.cpp
        extensions/diagnostics/diagnostics_lua_bridge.cpp
    )
    ark_add_standalone_extension(ark_ext_updater_plugin ark_updater_ext updater ${ARK_EXT_OPS}
        extensions/updater/plugin.cpp
        extensions/updater/updater_lua_bridge.cpp
    )
endif()

if (ARK_MONOLITHIC_BUNDLE)
    get_property(ark_bundled_ids GLOBAL PROPERTY ARK_BUNDLED_EXTENSION_IDS)
    list(LENGTH ark_bundled_ids ark_bundled_count)
    set(ark_bundled_entries "")
    foreach(extension_id IN LISTS ark_bundled_ids)
        list(APPEND ark_bundled_entries "ARK_BUNDLED_EXTENSION(${extension_id})")
    endforeach()
    list(JOIN ark_bundled_entries " " ark_bundled_entries)
    target_compile_definitions(ark_runtime PRIVATE
        ARK_MONOLITHIC_BUNDLE=1
        ARK_BUNDLED_EXTENSION_COUNT=${ark_bundled_count}
        "ARK_BUNDLED_EXTENSIONS=${ark_bundled_entries}"
    )
endif()

# -----------------------------------------------------------------------------
# iOS Platform Target -> libarkloader.dylib (bundled or standalone extensions)
# -----------------------------------------------------------------------------
if (IOS)
    enable_language(OBJCXX)
    if (DEFINED ARK_IOS_CROSS_LD64_RULE)
        set(CMAKE_OBJCXX_CREATE_SHARED_LIBRARY "${ARK_IOS_CROSS_LD64_RULE}")
    endif()
    add_library(arkloader SHARED
        platforms/ios/ios_hal.mm
        platforms/ios/ios_http.mm
        platforms/ios/ios_native_plugins.mm
        platforms/ios/ios_platform_bridge.mm
        platforms/ios/ios_platform_dialogs.mm
        platforms/ios/ios_platform_files.mm
        platforms/ios/ios_webview.mm
        platforms/ios/ios_runtime_config.mm
        platforms/ios/bootstrap.mm
    )
    set_target_properties(arkloader PROPERTIES
        OBJCXX_STANDARD 20
        OBJCXX_STANDARD_REQUIRED ON
        MACOSX_RPATH ON
        INSTALL_NAME_DIR "@rpath"
        BUILD_WITH_INSTALL_NAME_DIR ON
    )
    target_include_directories(arkloader PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/platforms/ios
        $<TARGET_PROPERTY:ark_data,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:ark_mod_net,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:ark_mod_platform_bridge,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:ark_mod_webview,INTERFACE_INCLUDE_DIRECTORIES>
    )
    target_link_libraries(arkloader PRIVATE
        ark_runtime
        "-framework Foundation"
        "-framework UIKit"
        "-framework CoreGraphics"
        "-framework ImageIO"
        "-weak_framework MetricKit"
        "-weak_framework OSLog"
        "-weak_framework WebKit"
    )
    target_compile_options(arkloader PRIVATE -fvisibility=hidden -fobjc-arc -Wall -Wextra)
    target_link_options(arkloader PRIVATE
        -Wl,-dead_strip
        -Wl,-exported_symbol,_ark_get_host_api
    )
endif()

# -----------------------------------------------------------------------------
# Standalone AArch64 Trampoline Execution Harness (M8.12: QEMU-user / ARM64 CI)
# -----------------------------------------------------------------------------
if (ARK_BUILD_ARM64_EXEC_TEST)
    add_executable(ark_test_arm64_trampoline_exec
        tests/arm64_trampoline_exec_test.cpp
        core/src/arm64_trampoline.cpp
    )
    target_include_directories(ark_test_arm64_trampoline_exec PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/core/include
        ${CMAKE_CURRENT_SOURCE_DIR}/sdk/c_api
    )
    if (NOT WIN32)
        enable_language(ASM)
        target_sources(ark_test_arm64_trampoline_exec PRIVATE core/src/arm64_vcall_thunk.S)
    endif()
    if (NOT MSVC)
        target_compile_options(ark_test_arm64_trampoline_exec PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# -----------------------------------------------------------------------------
# Host Unit & Baseline Regression Tests (Domain-Split Per-Test CTest Suites, E1)
# -----------------------------------------------------------------------------
if (ARK_BUILD_TESTS AND NOT ANDROID AND NOT IOS)
    enable_testing()

    add_library(ark_test_main STATIC tests/support/test_main.cpp)
    target_include_directories(ark_test_main PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(ark_test_main PRIVATE ark_arcaea_bindings)
    if (MSVC)
        target_compile_options(ark_test_main PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(ark_test_main PRIVATE -Wall -Wextra)
    endif()
    ark_apply_sanitizers(ark_test_main)

    # White-box unit test interface exposing per-module kernel headers without weakening production encapsulation
    add_library(ark_test_all_modules INTERFACE)
    target_include_directories(ark_test_all_modules INTERFACE ${CMAKE_CURRENT_BINARY_DIR}/generated)
    target_link_libraries(ark_test_all_modules INTERFACE
        ark_data
        ${ARK_KERNEL_MODULE_TARGETS}
    )

    function(ark_attach_first_party_extension_plugins target)
        add_dependencies(${target}
            ark_ext_live_art_plugin
            ark_ext_world_plugin
            ark_ext_partners_plugin
            ark_ext_story_plugin
            ark_ext_modes_plugin
            ark_ext_replay_plugin
            ark_ext_diagnostics_plugin
            ark_ext_updater_plugin
        )
        target_compile_definitions(${target} PRIVATE
            ARK_EXT_LIVE_ART_PLUGIN_PATH="$<TARGET_FILE:ark_ext_live_art_plugin>"
            ARK_EXT_WORLD_PLUGIN_PATH="$<TARGET_FILE:ark_ext_world_plugin>"
            ARK_EXT_PARTNERS_PLUGIN_PATH="$<TARGET_FILE:ark_ext_partners_plugin>"
            ARK_EXT_STORY_PLUGIN_PATH="$<TARGET_FILE:ark_ext_story_plugin>"
            ARK_EXT_MODES_PLUGIN_PATH="$<TARGET_FILE:ark_ext_modes_plugin>"
            ARK_EXT_REPLAY_PLUGIN_PATH="$<TARGET_FILE:ark_ext_replay_plugin>"
            ARK_EXT_DIAGNOSTICS_PLUGIN_PATH="$<TARGET_FILE:ark_ext_diagnostics_plugin>"
            ARK_EXT_UPDATER_PLUGIN_PATH="$<TARGET_FILE:ark_ext_updater_plugin>"
        )
        if (CMAKE_DL_LIBS)
            target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endfunction()

    function(ark_add_test_suite target)
        add_executable(${target} ${ARGN})
        target_link_libraries(${target} PRIVATE ark_test_main ark_runtime ark_loader ark_arcaea_bindings ark_sdk_cpp)
        if (target STREQUAL "ark_test_configuration")
            target_link_libraries(${target} PRIVATE ark_mod_registry ark_mod_gameplay)
        else()
            target_link_libraries(${target} PRIVATE ark_test_all_modules)
        endif()
        ark_attach_first_party_extension_plugins(${target})
        if (MSVC)
            target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
        ark_apply_sanitizers(${target})

        add_test(NAME "${target}.in_process"
                 COMMAND $<TARGET_FILE:${target}>
                 WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
        set_tests_properties("${target}.in_process" PROPERTIES
            LABELS in_process RUN_SERIAL TRUE SKIP_RETURN_CODE 77)

        if(ARK_ENABLE_SANITIZERS OR ARK_ENABLE_TSAN)
            add_test(NAME "${target}.in_process_stress"
                     COMMAND $<TARGET_FILE:${target}> --stress
                     WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
            set_tests_properties("${target}.in_process_stress" PROPERTIES
                LABELS in_process_stress RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
        endif()

        foreach(src IN LISTS ARGN)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${src}")
            file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/${src}" _reg_lines
                 REGEX "ARK_REGISTER_TEST\\([A-Za-z0-9_]+,[ ]*[A-Za-z0-9_]+\\)")
            foreach(_line IN LISTS _reg_lines)
                if (_line MATCHES "ARK_REGISTER_TEST\\(([A-Za-z0-9_]+),[ ]*([A-Za-z0-9_]+)\\)")
                    set(_case_suite "${CMAKE_MATCH_1}")
                    set(_case_name "${CMAKE_MATCH_2}")
                    add_test(
                        NAME "${_case_suite}.${_case_name}"
                        COMMAND $<TARGET_FILE:${target}> "--test-case=${_case_name}"
                        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                    )
                    set_tests_properties("${_case_suite}.${_case_name}" PROPERTIES
                        LABELS "${_case_suite}"
                        SKIP_RETURN_CODE 77
                    )
                endif()
            endforeach()
        endforeach()
    endfunction()

    ark_add_test_suite(ark_test_configuration
        tests/test_runtime_configuration.cpp
    )
    ark_add_test_suite(ark_test_wasm_host
        tests/test_wasm_host.cpp
    )
    ark_add_test_suite(ark_test_webview
        tests/test_webview.cpp
    )
endif()

if (ARK_BUILD_TESTS AND NOT ANDROID AND NOT IOS AND ARK_EXT_OPS)
    ark_add_test_suite(ark_test_ops_extensions
        tests/test_ops_extensions.cpp
    )
    target_link_libraries(ark_test_ops_extensions PRIVATE ark_miniz)
endif()

if (ARK_BUILD_TESTS AND NOT ANDROID AND NOT IOS AND ARK_EXT_PRESENTATION AND ARK_EXT_PLAY)
    ark_add_test_suite(ark_test_core_hooks
        tests/test_hooks.cpp
    )
    ark_add_test_suite(ark_test_shadow_vtable_and_events_v2
        tests/test_shadow_vtable_and_events_v2.cpp
    )
    ark_add_test_suite(ark_test_reflect_and_stdlib
        tests/test_reflect_and_stdlib.cpp
    )
    ark_add_test_suite(ark_test_wp230
        tests/test_wp230.cpp
    )
    ark_add_test_suite(ark_test_audio_catalog
        tests/test_audio.cpp
        tests/test_catalog.cpp
        tests/test_parser_extensions.cpp
    )
    ark_add_test_suite(ark_test_gameplay_charts
        tests/test_gameplay.cpp
        tests/test_live_charts.cpp
    )
    ark_add_test_suite(ark_test_ui_ipc
        tests/test_ui.cpp
        tests/test_ipc.cpp
    )
    ark_add_test_suite(ark_test_mods_sandbox
        tests/test_mods.cpp
        tests/test_legacy_mods.cpp
    )
    ark_add_test_suite(ark_test_extensions
        tests/test_story.cpp
        tests/test_modes_replay.cpp
    )
    ark_add_test_suite(ark_test_sdk_audit
        tests/test_sdk_audit.cpp
        tests/test_runtime_contracts.cpp
        tests/test_hook_contracts.cpp
        tests/test_sdk_contracts.cpp
        tests/test_mod_isolation.cpp
        tests/test_binding_profiles.cpp
        tests/test_aot_static_bridge.cpp
        tests/test_package_trust.cpp
        tests/test_api_extensions.cpp
        tests/test_backup_restore.cpp
        tests/test_ux_layout_settings.cpp
    )
    target_link_libraries(ark_test_sdk_audit PRIVATE ark_miniz)

    # Frame-hot host microbenchmark executable (TypedEventBus FastChannel, ModBus binary, Lua frame dispatch)
    add_executable(ark_bench_frame_hot tests/bench_frame_hot.cpp)
    target_include_directories(ark_bench_frame_hot PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(ark_bench_frame_hot PRIVATE
        ark_runtime
        ark_loader
        ark_arcaea_bindings
        ark_sdk_cpp
        ark_test_all_modules
    )
    ark_attach_first_party_extension_plugins(ark_bench_frame_hot)
    if (MSVC)
        target_compile_options(ark_bench_frame_hot PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(ark_bench_frame_hot PRIVATE -Wall -Wextra)
    endif()
    ark_apply_sanitizers(ark_bench_frame_hot)

    # Mod lifecycle, independent-process GC/memory, large catalog & scan benchmark executable
    add_executable(ark_bench_mod_lifecycle tests/bench_mod_lifecycle.cpp)
    target_include_directories(ark_bench_mod_lifecycle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(ark_bench_mod_lifecycle PRIVATE
        ark_runtime
        ark_loader
        ark_arcaea_bindings
        ark_sdk_cpp
        ark_test_all_modules
    )
    if (MSVC)
        target_compile_options(ark_bench_mod_lifecycle PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(ark_bench_mod_lifecycle PRIVATE -Wall -Wextra)
    endif()
    ark_apply_sanitizers(ark_bench_mod_lifecycle)
endif()

# -----------------------------------------------------------------------------
# Untrusted Input libFuzzer Targets (Clang + ASan + UBSan)
# -----------------------------------------------------------------------------
if (ARK_BUILD_FUZZERS AND NOT MSVC AND NOT ANDROID AND NOT IOS)
    function(ark_add_fuzzer_target target src)
        add_executable(${target} ${src})
        target_link_libraries(${target} PRIVATE ${ARGN})
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic
            -fsanitize=fuzzer,address,undefined
            -fno-omit-frame-pointer
            -fno-optimize-sibling-calls
        )
        target_link_options(${target} PRIVATE -fsanitize=fuzzer,address,undefined)
    endfunction()

    ark_add_fuzzer_target(ark_fuzz_json tests/fuzz/fuzz_json.cpp ark_fabric)
    ark_add_fuzzer_target(ark_fuzz_manifest tests/fuzz/fuzz_manifest.cpp ark_mod_discovery ark_fabric)
    ark_add_fuzzer_target(ark_fuzz_binding_profile tests/fuzz/fuzz_binding_profile.cpp ark_fabric)
    ark_add_fuzzer_target(ark_fuzz_aff tests/fuzz/fuzz_aff.cpp ark_mod_catalog ark_fabric)
    ark_add_fuzzer_target(ark_fuzz_ipc_jsonrpc tests/fuzz/fuzz_ipc_jsonrpc.cpp ark_mod_ipc ark_fabric)
    ark_add_fuzzer_target(ark_fuzz_amod_zip tests/fuzz/fuzz_amod_zip.cpp ark_data ark_fabric)
    ark_add_fuzzer_target(ark_fuzz_wasm_module tests/fuzz/fuzz_wasm_module.cpp ark_wasm_host ark_fabric)
endif()
