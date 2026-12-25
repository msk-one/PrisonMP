# Stamps a Windows binary with the product name and version that code signing
# requires of every signed file.
function(prisonmp_version_info target file_name description)
    set(PRISONMP_FILE_NAME "${file_name}")
    set(PRISONMP_FILE_DESCRIPTION "${description}")
    set(rc "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc")
    configure_file("${PROJECT_SOURCE_DIR}/cmake/version.rc.in" "${rc}" @ONLY)
    target_sources(${target} PRIVATE "${rc}")
endfunction()
