# The NUI host (prisonmp_nui.exe), built only when PRISONMP_CEF_ROOT names a
# CEF binary distribution (tools/fetch_cef.ps1 downloads the pinned one). The
# host and CEF's runtime files land together in bin/<config>/nui.

set(CEF_ROOT "${PRISONMP_CEF_ROOT}")
list(APPEND CMAKE_MODULE_PATH "${CEF_ROOT}/cmake")
set(USE_SANDBOX OFF CACHE BOOL "" FORCE)
find_package(CEF REQUIRED)

add_subdirectory(${CEF_LIBCEF_DLL_WRAPPER_PATH} libcef_dll_wrapper)

set(CEF_TARGET_OUT_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/nui")

add_executable(prisonmp_nui WIN32 src/host_main.cpp)
SET_EXECUTABLE_TARGET_PROPERTIES(prisonmp_nui)
add_dependencies(prisonmp_nui libcef_dll_wrapper)
target_include_directories(prisonmp_nui PRIVATE "${CEF_ROOT}" "${PROJECT_SOURCE_DIR}/client/src")
target_link_libraries(prisonmp_nui PRIVATE "${CEF_LIB_RELEASE}" libcef_dll_wrapper ${CEF_STANDARD_LIBS})
set_target_properties(prisonmp_nui PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin/Release/nui"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin/Debug/nui"
)
ADD_WINDOWS_MANIFEST("${CMAKE_CURRENT_SOURCE_DIR}/src" prisonmp_nui "exe")
prisonmp_version_info(prisonmp_nui prisonmp_nui.exe "PrisonMP page host")
COPY_FILES(prisonmp_nui "${CEF_BINARY_FILES}" "${CEF_BINARY_DIR}" "${CEF_TARGET_OUT_DIR}")
COPY_FILES(prisonmp_nui "${CEF_RESOURCE_FILES}" "${CEF_RESOURCE_DIR}" "${CEF_TARGET_OUT_DIR}")
