include("${VCPKG_ROOT_DIR}/triplets/x64-windows.cmake")
# The stock Windows Marisa port supports only static linkage.
if(PORT STREQUAL "marisa-trie")
    set(VCPKG_LIBRARY_LINKAGE static)
endif()
