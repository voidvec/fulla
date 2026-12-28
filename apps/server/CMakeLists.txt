cmake_minimum_required(VERSION 3.21)
# Phase 5 (A7, directory restructure): OAuth2Server/ became apps/server/ and
# the target/binary was renamed OAuth2Server -> fulla-server. Sources now
# live under src/ (main.cc, SchemaManager.*, bootstrap/, organization/);
# config files under config/; versioned SQL under migrations/ + seed/.
project(fulla-server VERSION ${FULLA_PROJECT_VERSION} LANGUAGES CXX)

# Find Dependencies
find_package(Drogon CONFIG REQUIRED)
# libcurl: kept explicit (also reaches here transitively via
# fulla::drogon since Phase 4 merged the old OAuth2Plugin OBJECT lib
# into that STATIC lib, PUBLIC-linking CURL::libcurl).
find_package(CURL REQUIRED)

# M3 Task 25 (fulla-sdk-refactor, design.md §6): main.cc's former
# monolithic body has been split into apps/server-style bootstrap/ modules
# (CorsSetup/SecurityHeaders/ExceptionHandlerSetup/OpenApiSetup/
# MigrationRunner/ControllerRegistration); main() itself now only wires
# them together.
file(GLOB BOOTSTRAP_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/bootstrap/*.cc")

# M5 Task 30 (fulla-sdk-refactor): product-level Organization management
# lives under apps/server/src/organization/ (design.md §5.4: Organization CRUD
# is a PRODUCT concern, not part of the reusable SDK). Same product-app
# compilation model as bootstrap/ -- globbed into the server executable.
file(GLOB ORGANIZATION_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/organization/*.cc")

# v1.4.0: open platform (self-service application registration) + org
# membership live at product level for the same §5.4 reason.
file(GLOB OPENPLATFORM_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/openplatform/*.cc")

add_executable(${PROJECT_NAME}
    src/main.cc
    src/SchemaManager.cc
    ${BOOTSTRAP_SRC}
    ${ORGANIZATION_SRC}
    ${OPENPLATFORM_SRC}
)

# Views
drogon_create_views(${PROJECT_NAME} ${CMAKE_CURRENT_SOURCE_DIR}/views
                    ${CMAKE_CURRENT_BINARY_DIR})

# fulla::drogon (M3 Task 20, verified mechanism -- see PROGRESS.md):
# linked as a PLAIN static library dependency, NOT whole-archive. All 15
# controllers + 2 filters + AuthService now live there with
# AutoCreation=false + explicit drogon::app().registerController() calls
# in main.cc (below), which establishes a real linker-visible reference so
# each controller's .obj is not dropped even without whole-archive -- this
# was verified end-to-end with a running OAuth2Server.exe and real HTTP
# requests (/health, /login, /api/admin/dashboard, /api/google/login all
# behave correctly).
# Phase 4 (A6): the bare OAuth2Plugin link is gone -- the plugin class
# merged into fulla::drogon; bootstrap's getPlugin<::OAuth2Plugin>()
# calls reference its symbols, which keeps the plugin TU (and its Drogon
# self-registration) alive out of the static lib.
target_link_libraries(${PROJECT_NAME} PRIVATE fulla::drogon CURL::libcurl)

# Additional includes
# H-5 (CR-3.10 sunset: remove with CoroSwitch): generate CoroInventorySummary.h
# at configure time from the canonical migration inventory so startup logs
# never drift from dual_mode / coro_only / sunset status.
get_filename_component(_fulla_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(_coro_inventory_json "${_fulla_repo_root}/tools/migration-inventory/coroutine-migration-inventory.json")
set(_coro_summary_dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(_coro_summary_header "${_coro_summary_dir}/CoroInventorySummary.h")
file(MAKE_DIRECTORY "${_coro_summary_dir}")

set(_coro_total 0)
set(_coro_dual_count 0)
set(_coro_dual_ids "")
set(_coro_coro_only_count 0)
set(_coro_sunset_count 0)
set(_coro_still_cb_count 0)
set(_coro_still_cb_statuses "")
if(EXISTS "${_coro_inventory_json}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_coro_inventory_json}")
    file(READ "${_coro_inventory_json}" _coro_inv_content)
    string(JSON _coro_total LENGTH "${_coro_inv_content}" "entries")
    if(_coro_total GREATER 0)
        math(EXPR _coro_last "${_coro_total} - 1")
        foreach(_idx RANGE 0 ${_coro_last})
            string(JSON _entry_status GET "${_coro_inv_content}" "entries" ${_idx} "status")
            string(JSON _entry_id GET "${_coro_inv_content}" "entries" ${_idx} "id")
            if(_entry_status STREQUAL "dual_mode")
                math(EXPR _coro_dual_count "${_coro_dual_count} + 1")
                list(APPEND _coro_dual_ids "${_entry_id}")
            elseif(_entry_status STREQUAL "coro_only")
                math(EXPR _coro_coro_only_count "${_coro_coro_only_count} + 1")
            elseif(_entry_status STREQUAL "sunset")
                math(EXPR _coro_sunset_count "${_coro_sunset_count} + 1")
            else()
                math(EXPR _coro_still_cb_count "${_coro_still_cb_count} + 1")
                string(MAKE_C_IDENTIFIER "${_entry_status}" _st_key)
                if(DEFINED _coro_status_cnt_${_st_key})
                    math(EXPR _coro_status_cnt_${_st_key} "${_coro_status_cnt_${_st_key}} + 1")
                else()
                    set(_coro_status_cnt_${_st_key} 1)
                    set(_coro_status_label_${_st_key} "${_entry_status}")
                    list(APPEND _coro_still_cb_statuses "${_st_key}")
                endif()
            endif()
        endforeach()
    endif()
else()
    message(WARNING "CoroInventorySummary: ${_coro_inventory_json} not found; startup summary will report 0 entries")
endif()
if(_coro_dual_ids)
    list(SORT _coro_dual_ids)
    string(JOIN "," _coro_dual_entries_str ${_coro_dual_ids})
else()
    set(_coro_dual_entries_str "none")
endif()
set(_coro_breakdown_parts "")
if(_coro_still_cb_statuses)
    list(SORT _coro_still_cb_statuses)
    foreach(_st_key IN LISTS _coro_still_cb_statuses)
        list(APPEND _coro_breakdown_parts "${_coro_status_label_${_st_key}}=${_coro_status_cnt_${_st_key}}")
    endforeach()
endif()
if(_coro_breakdown_parts)
    string(JOIN "," _coro_breakdown_str ${_coro_breakdown_parts})
else()
    set(_coro_breakdown_str "none")
endif()

string(REPLACE "\\" "\\\\" _coro_dual_entries_esc "${_coro_dual_entries_str}")
string(REPLACE "\"" "\\\"" _coro_dual_entries_esc "${_coro_dual_entries_esc}")
string(REPLACE "\\" "\\\\" _coro_breakdown_esc "${_coro_breakdown_str}")
string(REPLACE "\"" "\\\"" _coro_breakdown_esc "${_coro_breakdown_esc}")

set(_coro_summary_text "// Auto-generated from tools/migration-inventory/coroutine-migration-inventory.json by apps/server/CMakeLists.txt.
#pragma once

#include <cstddef>

namespace fulla::server::generated
{
inline constexpr std::size_t kCoroInventoryTotal = ${_coro_total};
inline constexpr std::size_t kCoroDualModeCount = ${_coro_dual_count};
inline constexpr const char *kCoroDualModeEntries = \"${_coro_dual_entries_esc}\";
inline constexpr std::size_t kCoroCoroOnlyCount = ${_coro_coro_only_count};
inline constexpr std::size_t kCoroSunsetCount = ${_coro_sunset_count};
inline constexpr std::size_t kCoroStillCallbackCount = ${_coro_still_cb_count};
inline constexpr const char *kCoroStillCallbackBreakdown = \"${_coro_breakdown_esc}\";
}  // namespace fulla::server::generated
")
set(_coro_write_needed TRUE)
if(EXISTS "${_coro_summary_header}")
    file(READ "${_coro_summary_header}" _coro_existing_text)
    if(_coro_existing_text STREQUAL _coro_summary_text)
        set(_coro_write_needed FALSE)
    endif()
endif()
if(_coro_write_needed)
    file(WRITE "${_coro_summary_header}" "${_coro_summary_text}")
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/organization
    ${CMAKE_CURRENT_SOURCE_DIR}/src/openplatform
    ${_coro_summary_dir}
)

# Compiler compatibility (shared module)
oauth2_apply_compat(${PROJECT_NAME})

# First-party warning level (shared module, included from the repo root)
oauth2_apply_warnings(${PROJECT_NAME})
oauth2_apply_sanitizer(${PROJECT_NAME})

# Copy Swagger UI to build directory (server-owned static assets, shipped
# with the server rather than living in the user-facing docs/ tree)
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/static/swagger-ui"
    "$<TARGET_FILE_DIR:${PROJECT_NAME}>/docs/api/swagger-ui"
)

# Keep out-of-process CTest wrappers on the current config without requiring a relink.
set(_server_config_output_dir "${CMAKE_CURRENT_BINARY_DIR}")
if(CMAKE_CONFIGURATION_TYPES)
    string(APPEND _server_config_output_dir "/$<CONFIG>")
endif()
add_custom_target(${PROJECT_NAME}-config ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_server_config_output_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/config/config.json"
    "${_server_config_output_dir}/config.json"
)
add_dependencies(${PROJECT_NAME} ${PROJECT_NAME}-config)

# Tests moved to top-level tests/ (Phase 7); mounted from the root
# CMakeLists.txt via add_subdirectory(tests).
