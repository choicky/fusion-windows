include("${VCPKG_ROOT_DIR}/triplets/x64-windows.cmake")
# The stock Windows Marisa port supports only static linkage.
if(PORT STREQUAL "marisa-trie")
    set(VCPKG_LIBRARY_LINKAGE static)
endif()

# These two libraries embed __FILE__ in exceptions. Keep diagnostics relocatable.
if(PORT MATCHES "^(marisa-trie|opencc)$")
    file(TO_NATIVE_PATH "${VCPKG_ROOT_DIR}" source_root)
    set(VCPKG_C_FLAGS "/experimental:deterministic /pathmap:\"${source_root}=.\"")
    set(VCPKG_CXX_FLAGS "${VCPKG_C_FLAGS}")
    set(VCPKG_LINKER_FLAGS "/PDBALTPATH:%_PDB%")
endif()
if(PORT STREQUAL "opencc")
    # Use the upstream empty defaults, never fall back to build-machine data or plugins.
    string(APPEND VCPKG_CXX_FLAGS " /UPKGDATADIR /UOPENCC_SEGMENTATION_PLUGIN_DIR /ULOCALEDIR")
endif()
