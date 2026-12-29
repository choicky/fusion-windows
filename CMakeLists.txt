cmake_minimum_required(VERSION 3.20)
project(FusionWindowsStage1 LANGUAGES CXX)

# FUSION_BUILD_ID is captured at configure time, so a tree must be reconfigured after a commit
# for the identity to match. An explicit -DFUSION_BUILD_ID=... always wins.
if(NOT DEFINED FUSION_BUILD_ID)
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
      OUTPUT_VARIABLE FUSION_BUILD_ID
      OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  endif()
endif()
if(NOT FUSION_BUILD_ID)
  set(FUSION_BUILD_ID "unknown build identity")
endif()

set(FUSION_GENERATED_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${FUSION_GENERATED_INCLUDE_DIR}/fusion")
configure_file(cmake/build_identity.hpp.in
               "${FUSION_GENERATED_INCLUDE_DIR}/fusion/build_identity.hpp" @ONLY)

option(FUSION_WITH_FCITX5 "Enable the Stage 4A out-of-process Fcitx Host (FusionHost.exe + IPC)" OFF)
option(FUSION_TIP_IPC "Build the IPC TIP and client tests without a local engine" OFF)
if(FUSION_WITH_FCITX5)
  set(FUSION_TIP_IPC ON)
endif()
if(MSVC AND FUSION_TIP_IPC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
  # A host application can have an older VC runtime loaded. Keep all x86
  # objects, including the static libraries linked into FusionTsf, on /MT.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
# The real-engine integration test types into the Host it connects to, so it runs
# only against an endpoint named here. Leave it unset and the test skips: the
# default endpoint is the installed product Host and the user's live data.
set(FUSION_STAGE4A_INTEGRATION_PIPE "" CACHE STRING
    "Isolated FusionHost pipe for stage4a_ipc_integration (empty = skip)")
if(FUSION_WITH_FCITX5)
  include(cmake/FcitxBackend.cmake)
endif()

add_library(FusionCore src/core.cpp)
target_include_directories(FusionCore PUBLIC include)
target_compile_features(FusionCore PUBLIC cxx_std_20)
set_target_properties(FusionCore PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(FusionCore PRIVATE /W4 /WX)
else()
  target_compile_options(FusionCore PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_library(FusionHost INTERFACE)
target_include_directories(FusionHost INTERFACE include)
target_link_libraries(FusionHost INTERFACE FusionCore)
target_compile_features(FusionHost INTERFACE cxx_std_20)

# Stage 2 semantic Mock Backend. It stays a test abstraction; the Stage 2.5 TSF
# shell links the same source as its semantic oracle (no second backend).
add_library(MockBackend tests/mock_backend.cpp)
target_link_libraries(MockBackend PUBLIC FusionHost)
target_include_directories(MockBackend PUBLIC tests)

if(WIN32 AND MSVC)
  add_executable(FusionTsfProfile tools/tsf/profile.cpp)
  target_link_libraries(FusionTsfProfile PRIVATE ole32)
  # Stage 2.5 real TSF/COM development shell (see docs/development.md for registration ownership).
  # Stage 4A: FusionTsf.dll no longer links Fcitx runtime directly.
  # FUSION_TIP_IPC also selects this path for a standalone client build.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
  file(STRINGS VERSION FUSION_VERSION LIMIT_COUNT 1)
  string(REPLACE "." "," FUSION_VERSION_FIELDS "${FUSION_VERSION}")
  string(SUBSTRING "${FUSION_BUILD_ID}" 0 7 FUSION_SHORT_ID)
  configure_file(cmake/tip_version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/tip_version.rc" @ONLY)
  add_library(FusionTsf SHARED
    "${CMAKE_CURRENT_BINARY_DIR}/tip_version.rc"
    src/tsf/guids.cpp
    src/tsf/key_map.cpp
    src/tsf/diag.cpp
    src/tsf/key_pairing.cpp
    src/tsf/semantic.cpp
    src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp
    src/tsf/candidate_view_paint.cpp
    src/tsf/candidate_view_detail.cpp
    src/tsf/candidate_palette.cpp
    src/tsf/display_attribute.cpp
    src/tsf/service.cpp
    src/tsf/input_indicator.cpp
    src/tsf/context_registry.cpp
    src/tsf/register.cpp
    src/tsf/dll.cpp
    src/tsf/FusionTsf.rc
    src/tsf/fusiontsf.def)
  target_include_directories(FusionTsf PRIVATE include src tests "${FUSION_GENERATED_INCLUDE_DIR}")
  target_compile_features(FusionTsf PRIVATE cxx_std_20)
  set_target_properties(FusionTsf PROPERTIES CXX_EXTENSIONS OFF)
  target_compile_options(FusionTsf PRIVATE /W4 /WX /utf-8)
  target_compile_definitions(FusionTsf PRIVATE UNICODE _UNICODE)
  target_link_libraries(FusionTsf PRIVATE FusionCore MockBackend ole32 advapi32 user32 gdi32)
  if(FUSION_TIP_IPC)
    # The existing TIP source guard selects IPC, never an in-process engine.
    target_compile_definitions(FusionTsf PRIVATE FUSION_WITH_FCITX5)
    # Client side only: the TSF DLL never hosts a pipe server.
    target_sources(FusionTsf PRIVATE
      src/ipc/pipe_client.cpp
      src/ipc/pipe_security.cpp
      src/ipc/ipc_backend.cpp)
  endif()

  # Stage 4A: out-of-process Fusion Host executable.
  # Links the real Fcitx backend and serves IPC requests from FusionTsf.dll.
  if(FUSION_WITH_FCITX5)
    add_executable(FusionHostExe
      src/host/main.cpp
      src/host/host_server.cpp
      src/host/host_diag.cpp
      src/host/package_paths.cpp
      src/ipc/pipe_server.cpp
      src/ipc/pipe_security.cpp
      src/ipc/pipe_security_server.cpp)
    target_include_directories(FusionHostExe PRIVATE include src)
    target_compile_features(FusionHostExe PRIVATE cxx_std_20)
    # Stage 6 WP4 A1: the packaged Host has no console window, so it is a Windows
    # subsystem binary. Console mode stays available through `--console`, and a
    # redirected stderr keeps working in both modes (the CRT binds stdio to the
    # inherited handle). shell32 is for CommandLineToArgvW.
    set_target_properties(FusionHostExe PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME FusionHost
      WIN32_EXECUTABLE TRUE)
    target_compile_definitions(FusionHostExe PRIVATE FUSION_WITH_FCITX5 NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(FusionHostExe PRIVATE /W4 /WX /utf-8)
    # userenv: DeriveAppContainerSidFromAppContainerName, for the search package's ACE.
  # Only the server side needs it, which is why it is not linked into FusionTsf.
  target_link_libraries(FusionHostExe PRIVATE FusionFcitxHost FusionCore shell32 userenv)

    # U7: the minimal per-user tray surface. Deliberately outside the Host (a
    # crashed Host cannot report itself) and outside the TSF DLL (one status
    # authority per user, not one per application). Only the R81 application
    # menu needs a Settings pipe client. No engine or Host linkage.
    add_executable(FusionTrayExe
      src/tray/main.cpp
      src/tray/application_menu.cpp
      src/ipc/pipe_client.cpp
      src/ipc/pipe_security.cpp
      src/tray/host_watch.cpp
      src/tray/settings_window.cpp)
    target_include_directories(FusionTrayExe PRIVATE include src)
    target_compile_features(FusionTrayExe PRIVATE cxx_std_20)
    set_target_properties(FusionTrayExe PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME FusionTray
      WIN32_EXECUTABLE TRUE)
    target_compile_definitions(FusionTrayExe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(FusionTrayExe PRIVATE /W4 /WX /utf-8)
    target_link_libraries(FusionTrayExe PRIVATE shell32 advapi32 user32)

  endif()
endif()

include(CTest)
if(BUILD_TESTING)
  if(FUSION_WITH_FCITX5)
    add_executable(stage3b tests/stage3b.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp)
    target_include_directories(stage3b PRIVATE src)
    target_compile_definitions(stage3b PRIVATE FUSION_WITH_FCITX5)
    target_compile_options(stage3b PRIVATE /W4 /WX /utf-8)
    target_link_libraries(stage3b PRIVATE FusionFcitxHost MockBackend)
    add_test(NAME stage3b_real_backend COMMAND stage3b)
  endif()

  if(WIN32 AND MSVC AND FUSION_TIP_IPC)
    add_executable(stage3c tests/stage3c.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp)
    target_include_directories(stage3c PRIVATE src)
    target_compile_definitions(stage3c PRIVATE FUSION_WITH_FCITX5)
    target_compile_options(stage3c PRIVATE /W4 /WX /utf-8)
    if(FUSION_WITH_FCITX5)
      target_link_libraries(stage3c PRIVATE FusionFcitxHost MockBackend)
      add_test(NAME stage3c_faithful_frontend COMMAND stage3c)
    else()
      target_compile_definitions(stage3c PRIVATE FUSION_CLIENT_TESTS_ONLY)
      target_link_libraries(stage3c PRIVATE MockBackend)
      add_test(NAME stage3c_client COMMAND stage3c)
    endif()

    # R76 protocol 14 on private pipes. Only the full build also samples the engine.
    add_executable(r76_wire_modes
      tests/r76_wire_modes.cpp
      src/ipc/pipe_client.cpp
      src/ipc/pipe_server.cpp
      src/ipc/pipe_security.cpp
      src/ipc/pipe_security_server.cpp
      src/ipc/ipc_backend.cpp
      src/host/host_server.cpp
      src/host/host_diag.cpp)
    target_include_directories(r76_wire_modes PRIVATE src)
    target_compile_features(r76_wire_modes PRIVATE cxx_std_20)
    target_compile_definitions(r76_wire_modes PRIVATE FUSION_WITH_FCITX5 NOMINMAX WIN32_LEAN_AND_MEAN
      _CRT_SECURE_NO_WARNINGS)
    target_compile_options(r76_wire_modes PRIVATE /W4 /WX /utf-8)
    if(FUSION_WITH_FCITX5)
      target_link_libraries(r76_wire_modes PRIVATE FusionFcitxHost MockBackend userenv)
      add_test(NAME r76_wire_modes COMMAND r76_wire_modes)
    else()
      target_compile_definitions(r76_wire_modes PRIVATE FUSION_CLIENT_TESTS_ONLY)
      target_link_libraries(r76_wire_modes PRIVATE MockBackend userenv)
      add_test(NAME r76_client_wire COMMAND r76_wire_modes)
    endif()
  endif()

  if(FUSION_WITH_FCITX5)
    # R53 measurement: a long-run soak of the real Host with Fcitx user data disabled. Not a
    # ctest entry — it runs for hours and measures rather than asserts.
    add_executable(soak
      tests/soak.cpp
      src/ipc/pipe_client.cpp
      src/ipc/pipe_security.cpp
      src/ipc/ipc_backend.cpp
      src/tsf/key_map.cpp
      src/tsf/semantic.cpp)
    target_include_directories(soak PRIVATE src)
    target_compile_features(soak PRIVATE cxx_std_20)
    target_compile_options(soak PRIVATE /W4 /WX /utf-8)
    target_link_libraries(soak PRIVATE MockBackend psapi)

    # R53 measurement: the full keyboard matrix against the real pinned engine. The full run is
    # a manual measurement (`key_matrix <outdir>`); the suite runs the subset the known cases
    # need, so a regression in what the stopgap claims fails here.
    add_executable(key_matrix tests/key_matrix.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp)
    target_include_directories(key_matrix PRIVATE src "${FUSION_GENERATED_INCLUDE_DIR}")
    target_compile_definitions(key_matrix PRIVATE FUSION_WITH_FCITX5)
    target_compile_options(key_matrix PRIVATE /W4 /WX /utf-8)
    target_link_libraries(key_matrix PRIVATE FusionFcitxHost MockBackend)
    add_test(NAME key_matrix_known_cases COMMAND key_matrix "${CMAKE_BINARY_DIR}" --quick)

  endif()

  if(WIN32 AND MSVC AND FUSION_TIP_IPC)
    # R70: a test-only DLL and helper process exercise the installer's read-only
    # stale-FusionTsf detector. The probe uses a .bin suffix so build-package.ps1's
    # bin\*.dll sweep never ships it; the test copies it to FusionTsf.dll in a
    # scratch directory under the R68 run root.
    add_library(r70_probe SHARED tests/r70_probe_dll.cpp)
    set_target_properties(r70_probe PROPERTIES PREFIX "" OUTPUT_NAME "r70-probe" SUFFIX ".bin")
    target_compile_options(r70_probe PRIVATE /W4 /WX /utf-8)
    add_executable(r70_holder tests/r70_holder.cpp)
    target_compile_options(r70_holder PRIVATE /W4 /WX /utf-8)
    find_program(R70_POWERSHELL_EXE NAMES powershell.exe
      PATHS "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0")
    if(NOT R70_POWERSHELL_EXE)
      message(FATAL_ERROR "R70 detector test requires Windows PowerShell 5.1")
    endif()
    add_test(NAME r70_stale_dll_notice
      COMMAND "${R70_POWERSHELL_EXE}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/package/tests/stale-dll-notice.tests.ps1"
        -BuildDir "${CMAKE_BINARY_DIR}" -SourceRoot "${CMAKE_CURRENT_SOURCE_DIR}"
        -PointerSize "${CMAKE_SIZEOF_VOID_P}")
  endif()

  if(FUSION_WITH_FCITX5)

    # U7: the tray's transition rules (no window, no desktop session needed).
    include(cmake/R69Tests.cmake)
    add_executable(tray_state tests/tray_state.cpp)
    target_include_directories(tray_state PRIVATE include src)
    target_compile_definitions(tray_state PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_features(tray_state PRIVATE cxx_std_20)
    target_compile_options(tray_state PRIVATE /W4 /WX /utf-8)
    add_test(NAME tray_state COMMAND tray_state)
    foreach(case cap_exit cap_unhealthy manual running marker session_end install startup busy)
      add_test(NAME r69_tray_${case} COMMAND tray_state ${case})
    endforeach()

    # Stage 5 closure: preedit contract / aux producers / hide signal against the
    # real pinned pinyin engine (in-process FusionFcitxHost, no TSF).
    add_executable(stage5_real_projection tests/stage5_real_projection.cpp)
    target_include_directories(stage5_real_projection PRIVATE src include)
    target_compile_features(stage5_real_projection PRIVATE cxx_std_20)
    target_compile_options(stage5_real_projection PRIVATE /W4 /WX /utf-8)
    target_link_libraries(stage5_real_projection PRIVATE FusionFcitxHost)
    add_test(NAME stage5_real_projection COMMAND stage5_real_projection)

    # R40 automatic scrolling against the same real pinned engine: the window of several
    # engine pages, the row step that follows the engine's own paging, the scroll-page step,
    # and a global-index selection out of that window.
    add_executable(candidate_auto_scroll tests/candidate_auto_scroll.cpp)
    target_include_directories(candidate_auto_scroll PRIVATE src include)
    target_compile_features(candidate_auto_scroll PRIVATE cxx_std_20)
    target_compile_options(candidate_auto_scroll PRIVATE /W4 /WX /utf-8)
    target_link_libraries(candidate_auto_scroll PRIVATE FusionFcitxHost)
    add_test(NAME candidate_auto_scroll COMMAND candidate_auto_scroll)
  endif()

  if(WIN32 AND MSVC AND FUSION_TIP_IPC)
    # R75: the candidate presentation transitions through the real TextService, CandidateView
    # and SemanticController, with test-owned windows and a scripted isolated backend.
    add_executable(candidate_refresh tests/candidate_refresh.cpp
      src/tsf/key_map.cpp src/tsf/semantic.cpp src/tsf/service.cpp src/tsf/input_indicator.cpp
      src/tsf/context_registry.cpp src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp src/tsf/candidate_view_paint.cpp
      src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp
      src/tsf/display_attribute.cpp src/tsf/key_pairing.cpp src/tsf/diag.cpp src/tsf/guids.cpp
      src/ipc/pipe_client.cpp src/ipc/pipe_security.cpp src/ipc/ipc_backend.cpp)
    target_include_directories(candidate_refresh PRIVATE include src tests
      "${FUSION_GENERATED_INCLUDE_DIR}")
    target_compile_features(candidate_refresh PRIVATE cxx_std_20)
    target_compile_definitions(candidate_refresh PRIVATE FUSION_WITH_FCITX5 FUSION_R69_FIXTURE
      FUSION_TSF_COM_FIXTURE UNICODE _UNICODE)
    target_compile_options(candidate_refresh PRIVATE /W4 /WX /utf-8)
    if(FUSION_WITH_FCITX5)
      target_link_libraries(candidate_refresh PRIVATE MockBackend FusionFcitxHost ole32 advapi32
        user32 gdi32)
    else()
      target_compile_definitions(candidate_refresh PRIVATE FUSION_CLIENT_TESTS_ONLY)
      target_link_libraries(candidate_refresh PRIVATE MockBackend ole32 advapi32 user32 gdi32)
    endif()
    add_test(NAME candidate_refresh_ownership COMMAND candidate_refresh ownership)
    foreach(mode dpi_key dpi_action reverse posted two_changes feedback burst pair_typing)
      add_test(NAME candidate_refresh_${mode} COMMAND candidate_refresh ${mode})
    endforeach()

  endif()

  if(FUSION_WITH_FCITX5)
    add_test(NAME candidate_refresh_grouping COMMAND candidate_refresh grouping)
    add_test(NAME candidate_refresh_engine_pair COMMAND candidate_refresh engine_pair)

    # The enhanced Chinese runtime inside the Host: the packed English lexicon supplies a
    # candidate for a Latin word and commits it, a Chinese syllable still commits the
    # Chinese word, and the auxiliary filter still defaults to Stroke (MoQi is a value of
    # that option, not a second switch).
    add_executable(mixed_runtime tests/mixed_runtime.cpp)
    target_include_directories(mixed_runtime PRIVATE src include)
    target_compile_features(mixed_runtime PRIVATE cxx_std_20)
    target_compile_options(mixed_runtime PRIVATE /W4 /WX /utf-8)
    target_link_libraries(mixed_runtime PRIVATE FusionFcitxHost)
    add_test(NAME mixed_runtime COMMAND mixed_runtime)
    foreach(size 5 6 7)
      foreach(mode pinyin shuangpin)
        add_test(NAME adoption_${mode}_${size} COMMAND mixed_runtime ${size} ${mode})
      endforeach()
    endforeach()
    foreach(mode off stroke moqi)
      add_test(NAME adoption_${mode} COMMAND mixed_runtime 6 ${mode})
    endforeach()
    add_test(NAME adoption_short COMMAND mixed_runtime 10 short)

    # The MoQi auxiliary filter end to end, on the same engine and the table the package
    # ships. It writes its own throwaway Fcitx profile (in %TEMP%) and never reads or
    # writes the owner's configuration.
    add_executable(moqi_filter tests/moqi_filter.cpp)
    target_include_directories(moqi_filter PRIVATE src include)
    target_compile_features(moqi_filter PRIVATE cxx_std_20)
    target_compile_options(moqi_filter PRIVATE /W4 /WX /utf-8)
    target_link_libraries(moqi_filter PRIVATE FusionFcitxHost)
    add_test(NAME moqi_filter COMMAND moqi_filter)

    # Pinyin dictionary management the way the settings window drives it: list, import,
    # enable, disable, delete, reload. It asserts what the candidate list does (an imported
    # word appears, a disabled one goes, a deleted one is gone) rather than that files exist,
    # and it writes its own throwaway Fcitx profile in %TEMP%.
    add_executable(dictionary_manager tests/dictionary_manager.cpp)
    target_include_directories(dictionary_manager PRIVATE src include
      "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fcitx-native/compat")
    target_compile_features(dictionary_manager PRIVATE cxx_std_20)
    target_compile_definitions(dictionary_manager PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
      _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    target_compile_options(dictionary_manager PRIVATE /W4 /WX /utf-8 /Zc:preprocessor
      /Zc:__cplusplus "/FI${CMAKE_CURRENT_SOURCE_DIR}/cmake/fcitx-native/compat/unistd.h")
    target_link_libraries(dictionary_manager PRIVATE FusionFcitxHost Fcitx5::Utils)
    add_test(NAME dictionary_manager COMMAND dictionary_manager)

    # Settings saves taken while a composition is live, and a write the filesystem refuses,
    # against the real pinned engine and Fcitx's own files. It needs a writable per-user
    # configuration directory, so it runs only when the launcher names a throwaway profile
    # (FUSION_TEST_SETTINGS_PROFILE, with APPDATA inside it); otherwise it prints SKIP and
    # connects to nothing. The product's profile is never read or written.
    add_executable(settings_save_while_composing tests/settings_save_while_composing.cpp
      src/tsf/key_map.cpp src/tsf/semantic.cpp)
    target_include_directories(settings_save_while_composing PRIVATE src include)
    target_compile_features(settings_save_while_composing PRIVATE cxx_std_20)
    target_compile_definitions(settings_save_while_composing PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(settings_save_while_composing PRIVATE /W4 /WX /utf-8)
    target_link_libraries(settings_save_while_composing PRIVATE FusionFcitxHost MockBackend)
    add_test(NAME settings_save_while_composing COMMAND settings_save_while_composing)
    set_tests_properties(settings_save_while_composing PROPERTIES
      SKIP_REGULAR_EXPRESSION "SKIP settings_save_while_composing")

    # The zh_CN punctuation subconfiguration is served through the real Host settings
    # transport, saved through the punctuation addon's own checked entry point, and checked
    # against Fcitx's canonical data file as well as the Host readback. It also drives one
    # press of # and a paired punctuation row through the real engine, and forces both halves
    # of a failed atomic save (a directory that cannot take the temporary file, and a target
    # held without delete sharing), so it needs the same throwaway profile rule as the other
    # file-backed settings checks.
    add_executable(punctuation_editor tests/punctuation_editor.cpp)
    # The compat directory is the same shim the Host compiles against; it is needed here
    # because the test includes Fcitx's own StandardPaths header to ask where the canonical
    # file lives.
    target_include_directories(punctuation_editor PRIVATE include cmake/fcitx-native/compat)
    target_compile_features(punctuation_editor PRIVATE cxx_std_20)
    target_compile_definitions(punctuation_editor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
      _CRT_SECURE_NO_WARNINGS)
    target_compile_options(punctuation_editor PRIVATE /W4 /WX /utf-8)
    # The ACL that denies "create files" for the failed-write case is applied with the
    # Win32 security API, which is not reached through the Host module. Fcitx5::Utils is
    # linked for one reason: the test asks StandardPaths where the addon's canonical file is
    # instead of assuming it from an environment variable, so it can refuse to run when that
    # directory is outside the throwaway profile.
    target_link_libraries(punctuation_editor PRIVATE FusionFcitxHost advapi32 Fcitx5::Utils)
    add_test(NAME punctuation_editor COMMAND punctuation_editor)
    set_tests_properties(punctuation_editor PROPERTIES
      SKIP_REGULAR_EXPRESSION "SKIP punctuation_editor")

    # The R67 QuickPhrase editor: the same fixture bytes decoded by the Host reader and by
    # the running pinned quickphrase addon, observed only through the product path (pinyin
    # v-mode -> IQuickPhrase::trigger/setBuffer -> panel candidates -> commitString), plus the
    # writer's round-trip, a disabled set's disappearance, Conflict, a locked file, Busy while
    # composing, backup retention and the largest shipped set. It needs a throwaway profile
    # whose StandardPaths user directories contain it (FUSION_TEST_QUICKPHRASE_PROFILE);
    # otherwise it prints SKIP and touches nothing.
    add_executable(quickphrase_editor tests/quickphrase_editor.cpp)
    target_include_directories(quickphrase_editor PRIVATE include cmake/fcitx-native/compat)
    target_compile_features(quickphrase_editor PRIVATE cxx_std_20)
    target_compile_definitions(quickphrase_editor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
      _CRT_SECURE_NO_WARNINGS)
    target_compile_options(quickphrase_editor PRIVATE /W4 /WX /utf-8)
    # Fcitx5::Utils: the test asks StandardPaths where the addon's own directories are, so it
    # can refuse to run unless both are inside the throwaway profile. bcrypt: the packaged
    # set files are hashed before and after.
    target_link_libraries(quickphrase_editor PRIVATE FusionFcitxHost Fcitx5::Utils bcrypt)
    add_test(NAME quickphrase_editor COMMAND quickphrase_editor)
    set_tests_properties(quickphrase_editor PROPERTIES
      SKIP_REGULAR_EXPRESSION "SKIP quickphrase_editor")

    # The candidate/preedit/panel outputFilter contract against the real pinned
    # Fcitx5 core: same projection source FusionHost.exe compiles, built with the
    # Host's own compiler settings, driven with engine-side OutputFilter consumers.
    add_executable(fcitx_candidate_filter
      tests/fcitx_candidate_filter.cpp src/fcitx/candidate_projection.cpp)
    target_include_directories(fcitx_candidate_filter PRIVATE src include
      "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fcitx-native/compat" "${PThreads4W_INCLUDE_DIR}")
    target_compile_features(fcitx_candidate_filter PRIVATE cxx_std_20)
    target_compile_definitions(fcitx_candidate_filter PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
      _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    target_compile_options(fcitx_candidate_filter PRIVATE /W4 /WX /utf-8 /Zc:preprocessor
      /Zc:__cplusplus "/FI${CMAKE_CURRENT_SOURCE_DIR}/cmake/fcitx-native/compat/unistd.h")
    target_link_libraries(fcitx_candidate_filter PRIVATE Fcitx5::Core)
    add_test(NAME fcitx_candidate_filter COMMAND fcitx_candidate_filter)

    # Dependency portability regression for the two MSVC empty-range guards in
    # cmake/patches/fcitx5-msvc.patch (fcitx-utils/utf8.h). Drives the real Fcitx
    # engine directly; it does not exercise or change TSF key admission.
    add_executable(fcitx_msvc_empty_range_guards tests/fcitx_msvc_empty_range_guards.cpp)
    target_include_directories(fcitx_msvc_empty_range_guards PRIVATE include cmake/fcitx-native/compat)
    target_compile_features(fcitx_msvc_empty_range_guards PRIVATE cxx_std_20)
    target_compile_options(fcitx_msvc_empty_range_guards PRIVATE /W4 /WX /utf-8)
    target_link_libraries(fcitx_msvc_empty_range_guards PRIVATE FusionFcitxHost Fcitx5::Utils)
    add_test(NAME fcitx_msvc_empty_range_guards COMMAND fcitx_msvc_empty_range_guards)
  elseif(WIN32 AND MSVC AND FUSION_TIP_IPC)
    include(cmake/R69Tests.cmake)
  endif()

  if(WIN32 AND MSVC)
    # Stage 4A IPC tests: the protocol, the IpcBackend client and the HostServer
    # transport are independent of Fcitx, so they compile and run in every
    # Windows/MSVC build (Mock-only included). Only the end-to-end
    # FusionHost.exe + real Fcitx mode needs an external Host in client builds.
    add_executable(stage4a
      tests/stage4a_ipc.cpp
      src/tsf/key_pairing.cpp
      src/ipc/pipe_client.cpp
      src/ipc/pipe_server.cpp
      src/ipc/pipe_security.cpp
      src/ipc/pipe_security_server.cpp
      src/ipc/ipc_backend.cpp
      src/host/host_server.cpp
      src/host/host_diag.cpp
      src/tsf/key_map.cpp
      src/tsf/semantic.cpp)
    target_include_directories(stage4a PRIVATE src)
    target_compile_features(stage4a PRIVATE cxx_std_20)
    # std::getenv in the integration mode; same convention as FusionFcitxHost.
    target_compile_definitions(stage4a PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(stage4a PRIVATE /W4 /WX /utf-8)
    target_link_libraries(stage4a PRIVATE MockBackend userenv)
    add_executable(tray_settings_window tests/tray_settings_window.cpp src/tray/settings_window.cpp)
    target_include_directories(tray_settings_window PRIVATE include src)
    target_compile_features(tray_settings_window PRIVATE cxx_std_20)
    target_compile_definitions(tray_settings_window PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(tray_settings_window PRIVATE /W4 /WX /utf-8)
    target_link_libraries(tray_settings_window PRIVATE user32)
    add_test(NAME tray_settings_window COMMAND tray_settings_window)

    # R58: the package-layout function, the one place that knows where the language
    # model lives. Platform paths only; no Fcitx and no real package.
    add_executable(package_paths tests/package_paths.cpp src/host/package_paths.cpp)
    target_include_directories(package_paths PRIVATE src)
    target_compile_features(package_paths PRIVATE cxx_std_20)
    target_compile_options(package_paths PRIVATE /W4 /WX /utf-8)
    add_test(NAME package_paths COMMAND package_paths)

    add_test(NAME stage4a_ipc_protocol COMMAND stage4a protocol)
    add_test(NAME stage4a_ipc_pipeendpoint COMMAND stage4a pipeendpoint)
    add_test(NAME stage4a_ipc_connectfailure COMMAND stage4a connectfailure)
    add_test(NAME stage4a_ipc_pipesecurity COMMAND stage4a pipesecurity)
    add_test(NAME stage4a_ipc_loopback COMMAND stage4a loopback)
    add_test(NAME stage4a_ipc_hostserver COMMAND stage4a hostserver)
    add_test(NAME stage4a_ipc_wp3singleton COMMAND stage4a wp3singleton)
    add_test(NAME stage4a_ipc_wp3shutdown COMMAND stage4a wp3shutdown)
    add_test(NAME stage4a_ipc_wp4stopevent COMMAND stage4a wp4stopevent)
    add_test(NAME stage4a_ipc_wp4sessionend COMMAND stage4a wp4sessionend)
    add_test(NAME stage4a_ipc_hostdiag COMMAND stage4a hostdiag)
    if(FUSION_WITH_FCITX5)
      target_compile_definitions(stage4a PRIVATE FUSION_WITH_FCITX5)
      target_link_libraries(stage4a PRIVATE FusionFcitxHost LibIME::Pinyin)
      # LibIME headers pull fcitx-utils, which needs the MSVC unistd shim the
      # Fcitx modules already force-include.
      target_include_directories(stage4a PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/fcitx-native/compat)
      target_compile_options(stage4a PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/cmake/fcitx-native/compat/unistd.h")
    endif()
    if(FUSION_TIP_IPC)
      target_compile_definitions(stage4a PRIVATE FUSION_TIP_IPC)
      add_test(NAME stage4a_ipc_integration COMMAND stage4a integration)
      # Without an explicit isolated endpoint the mode prints SKIP and connects to
      # nothing, so CTest has to report it as skipped rather than as a successful
      # integration run. Setting a variable on this process would not isolate the
      # Host anyway: it is already running, with its own environment and profile.
      set_tests_properties(stage4a_ipc_integration PROPERTIES
        SKIP_REGULAR_EXPRESSION "SKIP integration")
      if(FUSION_STAGE4A_INTEGRATION_PIPE)
        set_tests_properties(stage4a_ipc_integration PROPERTIES
          ENVIRONMENT "FUSION_STAGE4A_INTEGRATION_PIPE=${FUSION_STAGE4A_INTEGRATION_PIPE}")
      endif()

      # R58: the relocated-package ranking check. It needs a Host extracted from the
      # package and an isolated endpoint (the driver sets both); without the endpoint
      # it prints SKIP and connects to nothing.
      add_test(NAME stage4a_ipc_relocated COMMAND stage4a relocated)
      set_tests_properties(stage4a_ipc_relocated PROPERTIES
        SKIP_REGULAR_EXPRESSION "SKIP relocated")
      if(FUSION_STAGE4A_INTEGRATION_PIPE)
        set_tests_properties(stage4a_ipc_relocated PROPERTIES
          ENVIRONMENT "FUSION_STAGE4A_INTEGRATION_PIPE=${FUSION_STAGE4A_INTEGRATION_PIPE}")
      endif()
    endif()

    add_test(NAME r68_name_contract
      COMMAND "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0/powershell.exe"
        -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/test/check-name-contract.ps1")

    # Stage 4B reconnect / semantic-readiness / incarnation-fencing tests. They
    # drive the real product classes (IpcBackend + HostServer + the Stage 2.5/3C
    # semantic controller) against a deterministic Host-side test double, so they
    # build and run in every Windows/MSVC build (Mock-only included).
    add_executable(stage4b
      tests/stage4b_reconnect.cpp
      src/ipc/pipe_client.cpp
      src/ipc/pipe_server.cpp
      src/ipc/pipe_security.cpp
      src/ipc/pipe_security_server.cpp
      src/ipc/ipc_backend.cpp
      src/host/host_server.cpp
      src/host/host_diag.cpp
      src/tsf/key_map.cpp
      src/tsf/semantic.cpp)
    target_include_directories(stage4b PRIVATE src)
    target_compile_features(stage4b PRIVATE cxx_std_20)
    # std::getenv in the real-Host mode; same convention as stage4a.
    target_compile_definitions(stage4b PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(stage4b PRIVATE /W4 /WX /utf-8)
    target_link_libraries(stage4b PRIVATE MockBackend userenv)
    foreach(mode link failover cycles fencing contexts semantic)
      add_test(NAME stage4b_${mode} COMMAND stage4b ${mode})
    endforeach()
    if(FUSION_TIP_IPC)
      # Real FusionHost.exe process failover: needs the built Host executable and
      # the Fcitx runtime on PATH. FUSION_STAGE4B_SKIP_HOST_PROCESS skips them.
      target_sources(stage4b PRIVATE tests/stage4b_host_process.cpp)
      target_compile_definitions(stage4b PRIVATE FUSION_WITH_FCITX5)
      if(FUSION_WITH_FCITX5)
        target_link_libraries(stage4b PRIVATE FusionFcitxHost)
      endif()
      add_test(NAME stage4b_hostprocess COMMAND stage4b hostprocess)
      add_test(NAME stage4b_silentdeath COMMAND stage4b silentdeath)
      # Codex P2: a cached engine mode belongs to the Host that reported it. Two contexts on one
      # backend, a restart, and a key typed in the context that never reconnected.
      add_test(NAME stage4b_stalecache COMMAND stage4b stalecache)
      set(stage4b_skip_code 77)
      target_compile_definitions(stage4b PRIVATE FUSION_STAGE4B_SKIP_CODE=${stage4b_skip_code})
      set_tests_properties(stage4b_hostprocess stage4b_silentdeath stage4b_stalecache PROPERTIES
        SKIP_RETURN_CODE "${stage4b_skip_code}")
    endif()
  endif()
  add_library(FusionMock tests/mock.cpp)
  target_link_libraries(FusionMock PUBLIC FusionCore)
  target_include_directories(FusionMock PUBLIC tests)
  add_executable(rg0 tests/rg0.cpp)
  target_link_libraries(rg0 PRIVATE FusionMock)

  if(WIN32 AND MSVC)
  # R53 measurement: the T/K pairing counters, a pure state machine with no TSF in it.
  add_executable(key_pairing tests/key_pairing.cpp src/tsf/key_pairing.cpp)
  target_include_directories(key_pairing PRIVATE src)
  target_compile_features(key_pairing PRIVATE cxx_std_20)
  target_compile_options(key_pairing PRIVATE /W4 /WX /utf-8)
  add_test(NAME key_pairing_counters COMMAND key_pairing)

    add_executable(soak_isolation tests/soak_isolation.cpp)
    target_include_directories(soak_isolation PRIVATE include)
    target_compile_features(soak_isolation PRIVATE cxx_std_20)
    target_compile_options(soak_isolation PRIVATE /W4 /WX /utf-8)
    add_test(NAME soak_isolation COMMAND soak_isolation)

    add_executable(r53_overhead tests/r53_overhead.cpp src/tsf/diag.cpp src/tsf/key_pairing.cpp)
    target_include_directories(r53_overhead PRIVATE src)
    target_compile_features(r53_overhead PRIVATE cxx_std_20)
    target_compile_options(r53_overhead PRIVATE /W4 /WX /utf-8)

    # R75 test-only candidate paint/show benchmark. Never registered as a CTest and never
    # shipped: it must build on both the 2939ac9 baseline and the final refresh head.
    add_executable(r75_candidate_bench tests/r75_candidate_bench.cpp src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp src/tsf/candidate_view_paint.cpp src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp src/tsf/diag.cpp)
    target_include_directories(r75_candidate_bench PRIVATE include src tests)
    target_link_libraries(r75_candidate_bench PRIVATE MockBackend)
    target_compile_features(r75_candidate_bench PRIVATE cxx_std_20)
    target_compile_definitions(r75_candidate_bench PRIVATE UNICODE _UNICODE R75_BENCH_HAS_CAPACITY R75_BENCH_HAS_SETTINGS)
    target_compile_options(r75_candidate_bench PRIVATE /W4 /WX /utf-8)
    add_executable(diag_policy tests/diag_policy.cpp src/tsf/diag.cpp src/tsf/key_map.cpp
      src/tsf/key_pairing.cpp src/host/host_diag.cpp)
    foreach(mode tip override host)
      add_test(NAME diag_collision_${mode} COMMAND diag_policy collision-${mode})
    endforeach()
    add_test(NAME diag_host_default_off COMMAND diag_policy host-off)
    add_test(NAME diag_host_summary_retention COMMAND diag_policy host-on)
    target_include_directories(diag_policy PRIVATE src)
    target_compile_features(diag_policy PRIVATE cxx_std_20)
    target_compile_options(diag_policy PRIVATE /W4 /WX /utf-8)
    add_test(NAME diag_default_off COMMAND diag_policy default)
    add_test(NAME diag_optin_redacted COMMAND diag_policy optin)
  endif()

  add_executable(stage2 tests/stage2.cpp)
  target_link_libraries(stage2 PRIVATE MockBackend FusionMock)

  # Stage 2.5 adapter logic (key map + semantic controller) is platform-free.
  add_executable(tsf tests/tsf_semantic.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp)
  target_link_libraries(tsf PRIVATE MockBackend FusionMock)
  target_include_directories(tsf PRIVATE src)
  if(MSVC)
    target_compile_options(tsf PRIVATE /utf-8)
  endif()

  if(NOT MSVC)
    target_compile_options(FusionMock PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(rg0 PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(MockBackend PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(stage2 PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(tsf PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_executable(tsf_orchestration tests/tsf_orchestration.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp)
  target_link_libraries(tsf_orchestration PRIVATE MockBackend FusionMock)
  target_include_directories(tsf_orchestration PRIVATE src)
  if(MSVC)
    target_compile_options(tsf_orchestration PRIVATE /W4 /WX /utf-8)
  else()
    target_compile_options(tsf_orchestration PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  foreach(test routing cleanup termination recovery_write recovery_queue)
    add_test(NAME tsf_orchestration_${test} COMMAND tsf_orchestration ${test})
  endforeach()
  if(WIN32 AND MSVC)
    target_sources(tsf_orchestration PRIVATE tests/tsf_edit_fixture.cpp
      src/tsf/service.cpp src/tsf/input_indicator.cpp
      src/tsf/context_registry.cpp src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp
      src/tsf/candidate_view_paint.cpp src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp
      src/tsf/display_attribute.cpp src/tsf/key_pairing.cpp src/tsf/diag.cpp src/tsf/guids.cpp)
    target_include_directories(tsf_orchestration PRIVATE "${FUSION_GENERATED_INCLUDE_DIR}")
    target_compile_definitions(tsf_orchestration PRIVATE FUSION_TSF_COM_FIXTURE UNICODE _UNICODE)
    target_link_libraries(tsf_orchestration PRIVATE ole32 advapi32 user32 gdi32)
    foreach(test commit_after_refused_preedit commit_after_refused_start commit_cleanup async_order paired_commit
                 refused_selection_settext refused_selection_getrange
                 termination_preserving_cleanup termination_clearing_cleanup)
      add_test(NAME tsf_orchestration_${test} COMMAND tsf_orchestration ${test})
    endforeach()
  endif()
  # Stage 4C lifecycle obligations and teardown accounting are platform-free
  # decisions, so they are tested with the same portable sources.
  add_executable(tsf_lifecycle tests/tsf_lifecycle.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp)
  target_link_libraries(tsf_lifecycle PRIVATE MockBackend FusionMock)
  target_include_directories(tsf_lifecycle PRIVATE src)
  if(MSVC)
    target_compile_options(tsf_lifecycle PRIVATE /W4 /WX /utf-8)
  else()
    target_compile_options(tsf_lifecycle PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  foreach(test obligation teardown_clean teardown_unresolved composition_terminated
               identity_across_focus context_isolation open_declaration deferred_reset)
    add_test(NAME tsf_lifecycle_${test} COMMAND tsf_lifecycle ${test})
  endforeach()
  # R76 Display: per-binding mode sample and pure indicator decision. Always runs
  # (never skips), no TSF manager, registry or installed Host.
  add_executable(r76_indicator_display tests/r76_indicator_display.cpp src/tsf/key_map.cpp
    src/tsf/semantic.cpp)
  target_link_libraries(r76_indicator_display PRIVATE MockBackend FusionMock)
  target_include_directories(r76_indicator_display PRIVATE src)
  target_compile_features(r76_indicator_display PRIVATE cxx_std_20)
  if(MSVC)
    target_compile_options(r76_indicator_display PRIVATE /W4 /WX /utf-8)
  else()
    target_compile_options(r76_indicator_display PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME r76_indicator_display COMMAND r76_indicator_display)
  # R76 language-bar item and lifetime. Always runs (never skips) with injected
  # langbar manager/sink and icon seams, plus read-only loads from FusionTsf.dll
  # resources (never registers or advises any real TSF manager).
  if(WIN32 AND MSVC)
    add_executable(r76_input_indicator tests/r76_input_indicator.cpp
      src/tsf/input_indicator.cpp src/tsf/diag.cpp src/tsf/guids.cpp)
    target_include_directories(r76_input_indicator PRIVATE include src)
    target_compile_features(r76_input_indicator PRIVATE cxx_std_20)
    target_compile_definitions(r76_input_indicator PRIVATE UNICODE _UNICODE
      FUSION_TSF_DLL_PATH="$<TARGET_FILE:FusionTsf>")
    target_compile_options(r76_input_indicator PRIVATE /W4 /WX /utf-8)
    target_link_libraries(r76_input_indicator PRIVATE ole32 oleaut32 user32 gdi32 advapi32)
    add_dependencies(r76_input_indicator FusionTsf)
    add_test(NAME r76_input_indicator COMMAND r76_input_indicator)
    # R76 part 1 additive registration: all TSF managers and registry operations
    # injected as fakes (never real TSF or registry); brand lookup is read-only.
    add_executable(r76_registration tests/r76_registration.cpp
      src/tsf/register.cpp src/tsf/diag.cpp src/tsf/guids.cpp)
    target_include_directories(r76_registration PRIVATE include src)
    target_compile_features(r76_registration PRIVATE cxx_std_20)
    target_compile_definitions(r76_registration PRIVATE UNICODE _UNICODE
      FUSION_TSF_DLL_PATH="$<TARGET_FILE:FusionTsf>")
    target_compile_options(r76_registration PRIVATE /W4 /WX /utf-8)
    target_link_libraries(r76_registration PRIVATE ole32 oleaut32 user32 gdi32 advapi32 uuid)
    add_dependencies(r76_registration FusionTsf)
    add_test(NAME r76_registration COMMAND r76_registration)
  endif()
  # Stage 6 WP3 input-method selection is a platform-free decision (no Fcitx
  # instance), so it is tested without the engine.
  add_executable(wp3_input_methods tests/wp3_input_methods.cpp)
  target_include_directories(wp3_input_methods PRIVATE src)
  target_compile_features(wp3_input_methods PRIVATE cxx_std_20)
  if(MSVC)
    target_compile_options(wp3_input_methods PRIVATE /W4 /WX /utf-8)
  else()
    target_compile_options(wp3_input_methods PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME wp3_input_methods COMMAND wp3_input_methods)
  # Stage A settings/list protocol and the product-side list validation are pure
  # header logic (no Fcitx instance), so they build and run on every platform.
  add_executable(stage_a_settings tests/stage_a_settings.cpp)
  target_include_directories(stage_a_settings PRIVATE src include)
  target_compile_features(stage_a_settings PRIVATE cxx_std_20)
  if(MSVC)
    target_compile_options(stage_a_settings PRIVATE /W4 /WX /utf-8)
  else()
    target_compile_options(stage_a_settings PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  foreach(test protocol bounds validator)
    add_test(NAME stage_a_settings_${test} COMMAND stage_a_settings ${test})
  endforeach()
  # Stage 5 candidate projection/action decisions are platform-free controller
  # logic (the Win32 surface is smoke-tested on the real product path), so they
  # build with the same portable sources as tsf_lifecycle.
  add_executable(stage5_candidates tests/stage5_candidates.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp)
  target_link_libraries(stage5_candidates PRIVATE MockBackend FusionMock)
  target_include_directories(stage5_candidates PRIVATE src)
  if(MSVC)
    target_compile_options(stage5_candidates PRIVATE /W4 /WX /utf-8)
  else()
    target_compile_options(stage5_candidates PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  foreach(test page select refuse paging truncation focus utf16 preedit panel comment)
    add_test(NAME stage5_candidates_${test} COMMAND stage5_candidates ${test})
  endforeach()
  if(WIN32 AND MSVC)
    add_executable(tsf_context_registry
      tests/tsf_context_registry.cpp src/tsf/candidate_emoji.cpp src/tsf/context_registry.cpp src/tsf/semantic.cpp
      src/tsf/key_map.cpp src/tsf/diag.cpp)
    target_include_directories(tsf_context_registry PRIVATE src)
    # Exercise the production backend-binding path with a recording fake in both builds.
    target_compile_definitions(tsf_context_registry PRIVATE FUSION_WITH_FCITX5 UNICODE _UNICODE)
    target_compile_options(tsf_context_registry PRIVATE /W4 /WX /utf-8)
    target_link_libraries(tsf_context_registry PRIVATE MockBackend ole32 uuid)
    add_test(NAME tsf_context_registry_churn COMMAND tsf_context_registry churn)
    add_test(NAME tsf_context_registry_dead COMMAND tsf_context_registry dead)
    add_test(NAME tsf_context_registry_async_eviction COMMAND tsf_context_registry async_eviction)
    add_test(NAME tsf_context_registry_eviction_blocked COMMAND tsf_context_registry eviction_blocked)
  endif()
  # The candidate popup itself, on Windows: a stored layout value proves nothing about the
  # window, so this creates the real popup (the same window class, layout and paint path
  # the TSF service uses) and reads its actual rectangle back for each geometry. It is an
  # isolated process — no TIP, no installed product — so it is safe on a machine in daily
  # use. It does not cover a composition inside a real application.
  if(WIN32)
    add_executable(candidate_window_layout
      tests/candidate_window_layout.cpp tests/candidate_window_ownership.cpp src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp src/tsf/candidate_view_paint.cpp src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp src/tsf/diag.cpp)
    # Same include roots and same mock backend the TSF target itself uses: semantic.hpp
    # pulls the mock header in unconditionally, so the popup cannot be compiled alone.
    target_include_directories(candidate_window_layout PRIVATE include src tests)
    target_link_libraries(candidate_window_layout PRIVATE MockBackend)
    target_compile_features(candidate_window_layout PRIVATE cxx_std_20)
    target_compile_definitions(candidate_window_layout PRIVATE UNICODE _UNICODE)
    if(MSVC)
      target_compile_options(candidate_window_layout PRIVATE /W4 /WX /utf-8)
    endif()
    add_test(NAME candidate_window_layout COMMAND candidate_window_layout)
    # R75/D093: isolated tray receiver and the candidate-window Settings gear.
    add_executable(candidate_settings_gear tests/candidate_settings_gear.cpp
      src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp src/tsf/candidate_view_paint.cpp
      src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp src/tsf/diag.cpp)
    target_include_directories(candidate_settings_gear PRIVATE include src tests)
    target_link_libraries(candidate_settings_gear PRIVATE MockBackend)
    target_compile_features(candidate_settings_gear PRIVATE cxx_std_20)
    target_compile_definitions(candidate_settings_gear PRIVATE UNICODE _UNICODE)
    if(MSVC)
      target_compile_options(candidate_settings_gear PRIVATE /W4 /WX /utf-8)
    endif()
    add_test(NAME candidate_settings_gear COMMAND candidate_settings_gear)
    # R75: appearance, contrast, control placement, capacity and live-change checks.
    add_executable(candidate_appearance tests/candidate_appearance.cpp
      src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp src/tsf/candidate_view_paint.cpp
      src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp src/tsf/diag.cpp)
    target_include_directories(candidate_appearance PRIVATE include src tests)
    target_link_libraries(candidate_appearance PRIVATE MockBackend)
    target_compile_features(candidate_appearance PRIVATE cxx_std_20)
    target_compile_definitions(candidate_appearance PRIVATE UNICODE _UNICODE
      FUSION_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    if(MSVC)
      target_compile_options(candidate_appearance PRIVATE /W4 /WX /utf-8)
    endif()
    add_test(NAME candidate_appearance COMMAND candidate_appearance)
    add_executable(candidate_emoji tests/candidate_emoji.cpp src/tsf/candidate_emoji.cpp
      src/tsf/candidate_view.cpp src/tsf/candidate_view_paint.cpp
      src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp src/tsf/diag.cpp)
    target_include_directories(candidate_emoji PRIVATE include src tests)
    target_link_libraries(candidate_emoji PRIVATE MockBackend)
    target_compile_features(candidate_emoji PRIVATE cxx_std_20)
    target_compile_definitions(candidate_emoji PRIVATE UNICODE _UNICODE FUSION_EMOJI_TEST)
    if(MSVC)
      target_compile_options(candidate_emoji PRIVATE /W4 /WX /utf-8)
    endif()
    add_test(NAME candidate_emoji COMMAND candidate_emoji)
    if(FUSION_WITH_FCITX5)
      # Use the actual policy from build-native's source tree, only in the test.
      set(FUSION_PINYIN_SOURCE "${FUSION_FCITX5_ROOT}/../upstream/fcitx5-chinese-addons/im/pinyin"
          CACHE PATH "Pinned pinyin source directory for the Windows symbol test")
      # Test data comes from the pinned module. No pair table in the TIP.
      set(pair_source "${FUSION_PINYIN_SOURCE}/../../modules/punctuation/punctuation.cpp")
      if(EXISTS "${pair_source}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pair_source}")
        file(READ "${pair_source}" pair_module)
        string(REGEX MATCH "constexpr MarkPair pairs\\[\\] = [^;]+" pair_table "${pair_module}")
        if(NOT pair_table)
          message(FATAL_ERROR "Cannot locate the pinned punctuation pairs")
        endif()
        file(CONFIGURE OUTPUT "${FUSION_GENERATED_INCLUDE_DIR}/pair_fixture.inc" CONTENT "${pair_table};" @ONLY)
        target_compile_definitions(tsf_orchestration PRIVATE FUSION_PAIR_TABLE_TEST)
      endif()
      if(EXISTS "${FUSION_PINYIN_SOURCE}/symbolplacement.cpp")
        target_link_libraries(candidate_emoji PRIVATE dwrite)
        target_sources(candidate_emoji PRIVATE "${FUSION_PINYIN_SOURCE}/symbolplacement.cpp")
        target_include_directories(candidate_emoji PRIVATE "${FUSION_PINYIN_SOURCE}")
        target_compile_definitions(candidate_emoji PRIVATE FUSION_SYMBOL_PLACEMENT_TEST)
        add_test(NAME candidate_symbol_table COMMAND candidate_emoji
                 "${CMAKE_BINARY_DIR}/data/fcitx5/pinyin/symbols")
      endif()
    endif()
    # R46: which anchor a page is placed at is a decision about data the probe already holds,
    # so it is tested without TSF, a Host or an application. Windows-only because the result
    # code and the rectangles it reasons about are Win32's.
    add_executable(tsf_anchor_probe tests/tsf_anchor_probe.cpp)
    target_include_directories(tsf_anchor_probe PRIVATE src)
    target_compile_features(tsf_anchor_probe PRIVATE cxx_std_20)
    target_compile_definitions(tsf_anchor_probe PRIVATE UNICODE _UNICODE)
    if(MSVC)
      target_compile_options(tsf_anchor_probe PRIVATE /W4 /WX /utf-8)
    endif()
    add_test(NAME tsf_anchor_probe COMMAND tsf_anchor_probe)
    # R51: the head a busy Host puts in front of its refusal is a string the settings window
    # parses, and it needs only a process id — so it is checked on its own, with no Host, pipe or
    # composition in sight. Windows-only, because the process name it resolves is a Win32 one.
    add_executable(busy_holder tests/busy_holder.cpp)
    target_include_directories(busy_holder PRIVATE src)
    target_compile_features(busy_holder PRIVATE cxx_std_20)
    target_compile_definitions(busy_holder PRIVATE UNICODE _UNICODE)
    if(MSVC)
      target_compile_options(busy_holder PRIVATE /W4 /WX /utf-8)
    endif()
    add_test(NAME busy_holder COMMAND busy_holder)
  endif()
  # The projection outputFilter contract against the real Fcitx5 engine (system
  # libraries) on non-Windows builds, registered only when Fcitx5 development
  # libraries are found. The Windows FUSION_WITH_FCITX5 build registers the same
  # test against the pinned runtime above.
  if(NOT WIN32)
    find_package(Fcitx5Core QUIET CONFIG)
    if(Fcitx5Core_FOUND)
      add_executable(fcitx_candidate_filter
        tests/fcitx_candidate_filter.cpp src/fcitx/candidate_projection.cpp)
      target_include_directories(fcitx_candidate_filter PRIVATE src include)
      target_link_libraries(fcitx_candidate_filter PRIVATE Fcitx5::Core)
      target_compile_features(fcitx_candidate_filter PRIVATE cxx_std_20)
      target_compile_options(fcitx_candidate_filter PRIVATE -Wall -Wextra -Wpedantic -Werror)
      add_test(NAME fcitx_candidate_filter COMMAND fcitx_candidate_filter)
    endif()
  endif()
  foreach(test loss duplicate context stale order bounds pass terminal cancelled retry reference
               dependency_consumed dependency_write_failed dependency_rejected
               dependency_reconciled dependency_fenced dependency_coalesced)
    add_test(NAME rg0_${test} COMMAND rg0 ${test})
  endforeach()
  foreach(test state_path effect_path pass pass_barrier delay reorder duplicate stale restart
               reject indeterminate bound)
    add_test(NAME stage2_${test} COMMAND stage2 ${test})
  endforeach()
  foreach(test classification typing pass_paths fail_open reject backspace async_fallback
               drain_before_pass cancelled_recovery composition_terminated context_fence ordering repaired_boundaries)
    add_test(NAME tsf_${test} COMMAND tsf ${test})
  endforeach()
endif()
