if(FUSION_WITH_FCITX5)
  # Compile the stall into a separate executable. No test DLL can be picked up
  # by the package's runtime dependency copy.
  add_library(FusionFaultBackend OBJECT $<TARGET_PROPERTY:FusionFcitxHost,SOURCES>)
  foreach(prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    set_property(TARGET FusionFaultBackend PROPERTY ${prop} "$<TARGET_PROPERTY:FusionFcitxHost,${prop}>")
  endforeach()
  target_compile_features(FusionFaultBackend PRIVATE cxx_std_20)
  target_compile_definitions(FusionFaultBackend PRIVATE FUSION_R69_STALL)
  add_executable(FusionFaultHost WIN32 $<TARGET_PROPERTY:FusionHostExe,SOURCES>)
  target_compile_features(FusionFaultHost PRIVATE cxx_std_20)
  target_include_directories(FusionFaultHost PRIVATE include src)
  target_compile_definitions(FusionFaultHost PRIVATE FUSION_FCITX_HOST_BUILD
    $<TARGET_PROPERTY:FusionHostExe,COMPILE_DEFINITIONS>)
  target_compile_options(FusionFaultHost PRIVATE /W4 /WX /utf-8)
  target_link_libraries(FusionFaultHost PRIVATE FusionFaultBackend FusionCore shell32 userenv
    $<TARGET_PROPERTY:FusionFcitxHost,LINK_LIBRARIES>)
endif()

add_executable(r69_document tests/r69_document.cpp src/tsf/key_map.cpp src/tsf/semantic.cpp
  src/tsf/service.cpp src/tsf/input_indicator.cpp src/tsf/context_registry.cpp src/tsf/candidate_emoji.cpp src/tsf/candidate_view.cpp
  src/tsf/candidate_view_paint.cpp src/tsf/candidate_view_detail.cpp src/tsf/candidate_palette.cpp
  src/tsf/display_attribute.cpp src/tsf/key_pairing.cpp src/tsf/diag.cpp src/tsf/guids.cpp
  src/ipc/pipe_client.cpp src/ipc/pipe_security.cpp src/ipc/ipc_backend.cpp)
target_include_directories(r69_document PRIVATE src "${FUSION_GENERATED_INCLUDE_DIR}")
target_compile_definitions(r69_document PRIVATE FUSION_WITH_FCITX5 FUSION_R69_FIXTURE UNICODE _UNICODE)
target_compile_options(r69_document PRIVATE /W4 /WX /utf-8)
target_link_libraries(r69_document PRIVATE MockBackend FusionMock ole32 advapi32 user32 gdi32)
if(FUSION_WITH_FCITX5)
  add_dependencies(r69_document FusionHostExe FusionFaultHost)
endif()
foreach(case lazy_focus stall crash killed_letter killed_enter killed_tab killed_sync_enter killed_sync_tab
             transport_letter transport_enter transport_tab transport_sync_enter transport_sync_tab
             moved_letter moved_enter moved_tab moved_sync_letter moved_sync_enter moved_sync_tab
             moved_termination)
  add_test(NAME r69_${case} COMMAND r69_document ${case})
endforeach()
if(FUSION_WITH_FCITX5)
  foreach(case guard stale off exited retention rotation exit_during_capture replacement_during_capture)
    add_test(NAME r69_dump_${case}
      COMMAND "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0/powershell.exe"
        -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/r69_recovery.ps1" ${case})
  endforeach()
endif()
