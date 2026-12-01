# Mutation outputs have unique directories. Only drivers that actually request
# a DOS-drive lab need the session-wide drive lock; a variable/unknown request
# stays locked. The current lab calls are direct (none live in test headers).
# Match each group's ordinary driver too, so its fixtures cannot overlap with
# its unmodified control. Existing resource locks are always retained.
foreach(group IN LISTS WF_RELEASE_MUTATION_GROUPS)
  string(REPLACE "release_mutations_" "" driver "${group}")
  string(REGEX REPLACE "^test_" "" ordinary "${driver}")
  set_property(TEST ${group} APPEND PROPERTY RESOURCE_LOCK "wf_driver_${driver}")
  if(TEST ${ordinary})
    set_property(TEST ${ordinary} APPEND PROPERTY RESOURCE_LOCK "wf_driver_${driver}")
  endif()
  file(READ "${PROJECT_SOURCE_DIR}/tests/${driver}.c" driver_source)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/tests/${driver}.c")
  string(REGEX MATCHALL "p0_lab_open\\([^)]*\\)" lab_calls "${driver_source}")
  foreach(call IN LISTS lab_calls)
    if(NOT call MATCHES ",[ \t\r\n]*0[ \t\r\n]*\\)$")
      set_property(TEST ${group} APPEND PROPERTY RESOURCE_LOCK wf_dos_drive)
      break()
    endif()
  endforeach()
endforeach()

# Pass the whole-scenario watchdog to the ConPTY harness so consecutive
# functional waits leave time for failure evidence and teardown.
foreach(test product_tui ui_audit keyboard_profiles shutdown_go
    basic_file_operations state_gate first_run listing dirsize continue_session
    watch_e2e clipboard_e2e markdown_e2e fuzzy_e2e batch_e2e ntfsfacts_e2e
    hash_e2e tabs_e2e terminal_here_e2e resources_e2e git_e2e images_e2e
    search_e2e dupes_e2e syntax_e2e pictures lock_rename_e2e lock_copy_e2e)
  if(TEST ${test})
    get_test_property(${test} TIMEOUT seconds)
    math(EXPR milliseconds "${seconds} * 1000")
    set_property(TEST ${test} APPEND PROPERTY ENVIRONMENT
      "PIERO_E2E_RUN_TIMEOUT_MS=${milliseconds}")
  endif()
endforeach()
if(TEST clipboard_parse AND TEST release_mutations_test_clipboard)
  set_property(TEST clipboard_parse APPEND PROPERTY RESOURCE_LOCK wf_driver_test_clipboard)
endif()

# These tests enforce elapsed-time limits. Run them without other CTest work;
# concurrency must not change either the measured workload or its thresholds.
foreach(test listing_perf editor_perf decode_win_perf)
  if(TEST ${test})
    set_tests_properties(${test} PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
