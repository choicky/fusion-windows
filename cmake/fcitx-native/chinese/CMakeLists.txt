cmake_minimum_required(VERSION 3.20)
project(FusionNativeChinese LANGUAGES C CXX)
include(../common.cmake)
find_package(Fcitx5Core CONFIG REQUIRED)
find_package(LibIMEPinyin CONFIG REQUIRED)
# The stock config target supplies its own headers. With no pkg-config build prefix
# chttrans uses the Windows runtime's relocatable data/opencc directory.
set(CMAKE_FIND_PACKAGE_PREFER_CONFIG ON)
find_package(OpenCC CONFIG REQUIRED)
include_directories("${OPENCC_INCLUDE_DIR}")
# Keep absolute __FILE__ log strings out of the static addon objects.
file(TO_NATIVE_PATH "${FUSION_UPSTREAM_DIR}/fcitx5-chinese-addons" addon_source)
add_compile_options(/experimental:deterministic "/pathmap:${addon_source}=addons")
add_subdirectory("${FUSION_UPSTREAM_DIR}/fcitx5-chinese-addons" chinese)
