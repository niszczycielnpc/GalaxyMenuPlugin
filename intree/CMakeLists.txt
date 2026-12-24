# Built as a subdirectory of the OnionHEN source tree (see ../build.sh): the
# renderer and the loader reuse OnionHEN's remote ELF loader and process
# helpers, which are not part of the public plugin SDK.
# Written for OnionHEN v1.0.0-beta2, the last release with source.
cmake_minimum_required(VERSION 3.20)
project(galaxymenu C CXX ASM)

set(ONION_PLUGIN_ID GLXY00001)
set(ONION_PLUGIN_VERSION 0.45)
set(ONION_PLUGIN_NAME "Holendersky's galaxy menu")

get_filename_component(GALAXYMENU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
if(NOT ONIONHEN_PLUGIN_SDK_SOURCE)
	message(FATAL_ERROR "Set ONIONHEN_PLUGIN_SDK_SOURCE to an onionHEN-plugin-sdk checkout")
endif()

# ---- renderer: loaded into SceShellUI ---------------------------------------
# One tag per build, shared by the plugin and its renderer (see NM_READY_NAME).
string(TIMESTAMP NM_BUILD_TAG "%y%m%d%H%M%S" UTC)
add_executable(galaxymenu_renderer "${GALAXYMENU_DIR}/renderer/renderer.cpp")
onion_configure_executable(galaxymenu_renderer CXX_STANDARD 20 NO_CXX_PEDANTIC)
target_compile_options(galaxymenu_renderer PRIVATE -fno-exceptions -fno-rtti)
target_compile_definitions(galaxymenu_renderer PRIVATE NM_BUILD_TAG="${NM_BUILD_TAG}" NM_PLUGIN_ID="${ONION_PLUGIN_ID}")
target_include_directories(galaxymenu_renderer PRIVATE "${GALAXYMENU_DIR}/include")
target_link_libraries(galaxymenu_renderer PRIVATE onion_proc onion_ready onion_platform onion_detour)

# ---- plugin: the ELF OnionHEN starts from /data/OnionHEN/plugins ------------
configure_file("${GALAXYMENU_DIR}/include/plugin_config.h.in"
	"${CMAKE_CURRENT_BINARY_DIR}/generated/plugin_config.h" @ONLY)

set(_src "${GALAXYMENU_DIR}/source")
set(_sdk_runtime "${ONIONHEN_PLUGIN_SDK_SOURCE}/runtime")
add_executable(galaxymenu
	"${_src}/main.c" "${_src}/plugin_descriptor.c"
	"${_src}/nm_hub.c" "${_src}/nm_elf.c" "${_src}/nm_fan.c" "${_src}/nm_proc.c" "${_src}/nm_skin.c" "${_src}/nm_theme_data.c" "${_src}/nm_sys.c" "${_src}/nm_music.c" "${_src}/nm_audio.c"
	"${_src}/nm_session.c" "${_src}/nm_hen.c" "${_src}/nm_settings.c" "${_src}/nm_inject.c"
	"${_src}/nc_client.c" "${_src}/nc_values.c" "${_src}/nc_scan.c" "${_src}/nc_freeze.c"
	"${_src}/nc_loader.c" "${_src}/nc_menu.c" "${_src}/nc_ui.c" "${_src}/nc_settings.c"
	"${_src}/fx_settings.c" "${_src}/fx_state.c"
	"${_sdk_runtime}/host_api.c" "${_sdk_runtime}/status.c" "${_sdk_runtime}/transport.c"
	"${_sdk_runtime}/services.c" "${_sdk_runtime}/runtime.c" "${_sdk_runtime}/event_bus.c"
	"${_sdk_runtime}/client.c" "${_sdk_runtime}/ui.c" "${_sdk_runtime}/ui_client.c"
	"${_sdk_runtime}/ui_event.c")
onion_configure_executable(galaxymenu C_STANDARD 11 CXX_STANDARD 20 OUTPUT_NAME "${ONION_PLUGIN_ID}.elf" NO_STRIP)
set_target_properties(galaxymenu PROPERTIES LINKER_LANGUAGE CXX)
# The artwork is a lot of per-pixel arithmetic: worth optimising for speed.
set_source_files_properties("${_src}/nm_skin.c" PROPERTIES COMPILE_OPTIONS "-O3;-ffast-math")

# .incbin is invisible to the dependency scanner.
set_source_files_properties("${_src}/nm_inject.c" PROPERTIES
	OBJECT_DEPENDS "${ONIONHEN_OUT_BIN}/galaxymenu_renderer.elf")
target_compile_definitions(galaxymenu PRIVATE
	NM_BUILD_TAG="${NM_BUILD_TAG}"
	NM_RENDERER_ELF="${ONIONHEN_OUT_BIN}/galaxymenu_renderer.elf")

add_dependencies(galaxymenu galaxymenu_renderer)
target_include_directories(galaxymenu PRIVATE
	"${GALAXYMENU_DIR}/include"
	"${CMAKE_CURRENT_BINARY_DIR}/generated"
	"${ONIONHEN_PLUGIN_SDK_SOURCE}/include")
target_link_libraries(galaxymenu PRIVATE
	NineS onion_elfldr onion_proc onion_ready onion_platform
	SceNotification SceSystemService SceNet kernel_sys)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_custom_command(TARGET galaxymenu POST_BUILD
	COMMAND ${CMAKE_OBJCOPY} --strip-unneeded --keep-section=.onion_plugin $<TARGET_FILE:galaxymenu>
	COMMAND "${Python3_EXECUTABLE}" "${ONIONHEN_PLUGIN_SDK_SOURCE}/tools/inspect_plugin.py"
		$<TARGET_FILE:galaxymenu> --expect-id ${ONION_PLUGIN_ID}
		--expect-version ${ONION_PLUGIN_VERSION} --quiet
	COMMAND "${Python3_EXECUTABLE}" "${GALAXYMENU_DIR}/tools/make_etahen_plugin.py"
		$<TARGET_FILE:galaxymenu> "${ONIONHEN_OUT_BIN}/${ONION_PLUGIN_ID}.plugin"
		${ONION_PLUGIN_ID} ${ONION_PLUGIN_VERSION}
	COMMENT "Stripping and validating ${ONION_PLUGIN_ID}.elf"
	VERBATIM)
