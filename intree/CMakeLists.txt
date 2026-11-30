# Built as a subdirectory of the OnionHEN source tree (see ../build.sh): the
# renderer and the loader reuse OnionHEN's remote ELF loader and process
# helpers, which are not part of the public plugin SDK.
cmake_minimum_required(VERSION 3.20)
project(galaxymenu C CXX ASM)

set(ONION_PLUGIN_ID GLXY00001)
set(ONION_PLUGIN_VERSION 0.11)
set(ONION_PLUGIN_NAME "Holendersky's galaxy menu")

get_filename_component(GALAXYMENU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
if(NOT ONIONHEN_PLUGIN_SDK_SOURCE)
	message(FATAL_ERROR "Set ONIONHEN_PLUGIN_SDK_SOURCE to an onionHEN-plugin-sdk checkout")
endif()

onion_module_prologue(C_STANDARD 11 CXX_STANDARD 20)
onion_output_dirs()

set(SCREENFX_FLAGS "${ONION_PS5_TARGET_FLAGS} -fPIC -fPIE -march=znver2 -Wall -Werror -fstack-protector-all -ffunction-sections -fdata-sections")
set(CMAKE_C_FLAGS "${SCREENFX_FLAGS}")
set(CMAKE_CXX_FLAGS "${SCREENFX_FLAGS} -fno-exceptions -fno-rtti")
set(CMAKE_C_FLAGS_RELEASE "-Os -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-Os -DNDEBUG")

# ---- renderer: loaded into SceShellUI ---------------------------------------
# One tag per build, shared by the plugin and its renderer (see NM_READY_NAME).
string(TIMESTAMP NM_BUILD_TAG "%y%m%d%H%M%S" UTC)
add_executable(galaxymenu_renderer "${GALAXYMENU_DIR}/renderer/renderer.cpp")
target_compile_definitions(galaxymenu_renderer PRIVATE NM_BUILD_TAG="${NM_BUILD_TAG}" NM_PLUGIN_ID="${ONION_PLUGIN_ID}")
set_target_properties(galaxymenu_renderer PROPERTIES OUTPUT_NAME "galaxymenu_renderer.elf")
target_link_options(galaxymenu_renderer PRIVATE "-Wl,--gc-sections" "-Wl,--icf=safe")
add_dependencies(galaxymenu_renderer onion_proc onion_platform onion_ready)
target_include_directories(galaxymenu_renderer PRIVATE
	"${PROJECT_ROOT}/libonion_proc/include"
	"${PROJECT_ROOT}/libonion_platform/include"
	"${PROJECT_ROOT}/include"
	"${GALAXYMENU_DIR}/include")
target_link_directories(galaxymenu_renderer PUBLIC "${ONIONHEN_PS5_STUB_DIR}")
target_link_libraries(galaxymenu_renderer PUBLIC onion_proc onion_ready onion_platform)
onion_strip_debug(galaxymenu_renderer)

# ---- plugin: the ELF OnionHEN starts from /data/OnionHEN/plugins ------------
configure_file("${GALAXYMENU_DIR}/include/plugin_config.h.in"
	"${CMAKE_CURRENT_BINARY_DIR}/generated/plugin_config.h" @ONLY)

set(_sdk_runtime "${ONIONHEN_PLUGIN_SDK_SOURCE}/runtime")
add_executable(galaxymenu
	"${GALAXYMENU_DIR}/source/main.c"
	"${GALAXYMENU_DIR}/source/plugin_descriptor.c"
	"${GALAXYMENU_DIR}/source/nc_client.c"
	"${GALAXYMENU_DIR}/source/nc_values.c"
	"${GALAXYMENU_DIR}/source/nc_scan.c"
	"${GALAXYMENU_DIR}/source/nc_freeze.c"
	"${GALAXYMENU_DIR}/source/nc_loader.c"
	"${GALAXYMENU_DIR}/source/nc_menu.c"
	"${GALAXYMENU_DIR}/source/nc_ui.c"
	"${GALAXYMENU_DIR}/source/nc_settings.c"
	"${GALAXYMENU_DIR}/source/nm_hub.c"
	"${GALAXYMENU_DIR}/source/nm_sys.c"
	"${GALAXYMENU_DIR}/source/nm_music.c"
	"${GALAXYMENU_DIR}/source/nm_settings.c"
	"${GALAXYMENU_DIR}/source/nm_inject.c"
	"${GALAXYMENU_DIR}/source/fx_settings.c"
	"${GALAXYMENU_DIR}/source/fx_state.c"
	"${_sdk_runtime}/host_api.c" "${_sdk_runtime}/status.c" "${_sdk_runtime}/transport.c"
	"${_sdk_runtime}/services.c" "${_sdk_runtime}/runtime.c" "${_sdk_runtime}/event_bus.c"
	"${_sdk_runtime}/client.c" "${_sdk_runtime}/ui.c" "${_sdk_runtime}/ui_client.c"
	"${_sdk_runtime}/ui_event.c")
set_target_properties(galaxymenu PROPERTIES OUTPUT_NAME "${ONION_PLUGIN_ID}.elf" LINKER_LANGUAGE CXX)
target_link_options(galaxymenu PRIVATE "-Wl,--gc-sections")

# .incbin is invisible to the dependency scanner.
set_source_files_properties("${GALAXYMENU_DIR}/source/nm_inject.c" PROPERTIES
	OBJECT_DEPENDS "${ONIONHEN_OUT_BIN}/galaxymenu_renderer.elf")
target_compile_definitions(galaxymenu PRIVATE
	NM_BUILD_TAG="${NM_BUILD_TAG}"
	NM_RENDERER_ELF="${ONIONHEN_OUT_BIN}/galaxymenu_renderer.elf")

add_dependencies(galaxymenu galaxymenu_renderer NineS onion_elfldr onion_proc onion_platform onion_ready)
target_include_directories(galaxymenu PRIVATE
	"${GALAXYMENU_DIR}/include"
	"${CMAKE_CURRENT_BINARY_DIR}/generated"
	"${ONIONHEN_PLUGIN_SDK_SOURCE}/include"
	"${PROJECT_ROOT}/libonion_proc/include"
	"${PROJECT_ROOT}/libonion_platform/include"
	"${PROJECT_ROOT}/include")
target_link_directories(galaxymenu PUBLIC "${ONIONHEN_PS5_STUB_DIR}")
target_link_libraries(galaxymenu PUBLIC
	NineS onion_elfldr onion_proc onion_ready onion_platform
	SceNotification SceSystemService SceAudioOut SceNet kernel_sys)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_custom_command(TARGET galaxymenu POST_BUILD
	COMMAND ${CMAKE_OBJCOPY} --strip-unneeded --keep-section=.onion_plugin $<TARGET_FILE:galaxymenu>
	COMMAND "${Python3_EXECUTABLE}" "${ONIONHEN_PLUGIN_SDK_SOURCE}/tools/inspect_plugin.py"
		$<TARGET_FILE:galaxymenu> --expect-id ${ONION_PLUGIN_ID}
		--expect-version ${ONION_PLUGIN_VERSION} --quiet
	COMMENT "Stripping and validating ${ONION_PLUGIN_ID}.elf"
	VERBATIM)
