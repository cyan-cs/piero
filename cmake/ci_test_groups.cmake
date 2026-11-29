# Each registered test must be assigned explicitly to one CI group.
# Mutation lanes use historical case runtimes; the state-gate run has its own lane.
function(wf_label_ci_tests group)
  foreach(test IN LISTS ARGN)
    if(TEST "${test}")
      set_property(TEST "${test}" APPEND PROPERTY LABELS "ci-group-${group}")
    endif()
  endforeach()
endfunction()

wf_label_ci_tests(core
  about_read app archive archive_metadata archive_ui archive_unicode
  archive_worker asan_pool asan_pool_dll assoc_faults batch_ui batchlog
  batchplan benchmark_schema blocking build_version bulkname check_package
  choice ci_banned_apis ci_cache cli clip_ui clipboard_fixture clipboard_parse
  color_depth config confirm conpty_sync copy_source_faults copy_ui
  copyengine_faults copyjournal_error copyjournal_inventory copyjournal_legacy
  copyworker_midtransfer copyworker_startup cross_move_gate debounce decode_wire
  diag_format dir dir_alloc dir_preview dircache dirsize_ui draftwriter
  draftwriter_alloc dupes e2e_ui_bounds edit_io_clipboard edit_io_drafts edit_ui
  editor editor_alloc editor_compat edraft eenc eenc_alloc efile_faults ekeymap
  esession esyntax etext exline frame fuzzy fuzzy_ui git_edit git_resolver
  git_ui gitproc_memory graphics hash_ui hits_ui i18n image_check image_ui
  image_wire imageworker_async info ini_edit installer_directory installer_path
  installer_path_fault integrity_faults keymap keymap_alloc lab_exit_unmaps
  language_catalog language_files language_missing language_relocation
  launch_class launch_fat layout license_audit license_checkout license_notices
  linediff_bound loc lock_policy lock_ui main_session markdown markdown_alloc
  markdown_ui mem mouse_ui move_ui mutation_tools name native_cursor
  navigation_memory ntfsfacts open_ui operations_ui owned_faults owned_integrity
  owned_record p0_area p0_area_close p0_permissions p0_sgr package_windows path
  path_bar pcplace pe_imports pixcell pixmap preflight_batch preflight_results
  prepare_baseline preview preview_app preview_stability private_owner
  proc_attributes_decoder proc_attributes_git proc_attributes_ssh process_facts
  process_snapshot publication_audit publication_paths query recovery_cli
  recovery_journal recovery_log recovery_partial recovery_store recycle_faults
  retry sanitizer_bundle_faults sanitizer_bundle_files sanitizer_decoder_loader
  sanitizer_runtime_identity savemodel scratch_sweep sel session session_alloc
  session_ui sftp sftpc sftpplace sftpplace_proc sha256 sixel sixel_conpty
  sixel_worker sizeworker_bounds slot slotfile smartgo_path source_guard_faults
  sshcmd sshproc stage_faults startup state_dir syntax_codegen syntax_core
  syntax_host syntax_ui syntax_worker table tabs term_caps term_edit_input
  term_input terminal_ui text theme treewalk undo_partial update_worker updates
  verify vimkeys watch_close watch_notifications weakid worker_lifecycle wsl_ui
  wslops xfer
)
wf_label_ci_tests(integration
  async_win basic_file_operations batch_e2e
  candworker_win clipboard clipboard_e2e config_save_win config_win
  continue_session copy_acceptance copy_source_win copyengine_win copyworker_win
  dechost_win decode_win decoder_startup diag_win dirpreview_win dirsize
  dupes_e2e edit_win editor_perf editworker_win efile_win enum_win extract_win
  first_run fs_lifetime fuzzy_e2e fuzzyworker_win git git_e2e git_real
  git_worker hash_dependency hash_e2e i18n_ui image_hostile image_hostile_host
  images_e2e imageworker_precondition imageworker_win integrity_batch
  integrity_win keyboard_profiles launchworker_win listing listing_perf lock
  lock_copy_e2e lock_rename_e2e markdown_e2e ntfsfacts_e2e p0_s08s10 pictures
  preview_lifetime preview_win product_tui recovery_win
  resources_e2e run_win sanitizer_detect_asan sanitizer_detect_dll_global
  sanitizer_detect_ubsan sanitizer_product_version search_e2e searchworker_win
  shutdown_go sizeworker_win source_guard_win state_gate
  syntax_e2e syntax_loader table_win tabs_e2e terminal
  terminal_here_e2e theme_ui ui_audit verify_win watch_e2e wsl_real
  xfer_lifetime xfer_win
)
wf_label_ci_tests(crash-recovery
  batchexec batchworker_win storage_evidence storage_win
  copyengine_mid_copy_crash copyengine_overwrite_crash efile_overwrite_crash recovery_crash
)
wf_label_ci_tests(mutation-a
  log_mutations release_mutations_test_app release_mutations_test_blocking
  release_mutations_test_choice release_mutations_test_clip_ui
  release_mutations_test_clipboard release_mutations_test_copy_source_win
  release_mutations_test_copy_ui release_mutations_test_copyjournal_error
  release_mutations_test_cross_move_gate release_mutations_test_dechost_win
  release_mutations_test_decode_win release_mutations_test_dirsize_ui
  release_mutations_test_draftwriter release_mutations_test_dupes
  release_mutations_test_edraft release_mutations_test_efile_win
  release_mutations_test_esession release_mutations_test_exline
  release_mutations_test_fuzzyworker_win release_mutations_test_git_ui
  release_mutations_test_git_worker release_mutations_test_hash_ui
  release_mutations_test_image_hostile release_mutations_test_loc
  release_mutations_test_lock release_mutations_test_lock_ui
  release_mutations_test_markdown release_mutations_test_markdown_ui
  release_mutations_test_mouse_ui release_mutations_test_navigation_memory
  release_mutations_test_operations_ui release_mutations_test_query
  release_mutations_test_retry release_mutations_test_session
  release_mutations_test_session_ui release_mutations_test_sftp
  release_mutations_test_sftpplace release_mutations_test_sftpplace_proc
  release_mutations_test_sizeworker_win release_mutations_test_sshcmd
  release_mutations_test_state_dir release_mutations_test_syntax_ui
  release_mutations_test_table release_mutations_test_tabs
  release_mutations_test_theme_ui release_mutations_test_treewalk
  release_mutations_test_worker_lifecycle release_mutations_test_wsl_ui
  release_mutations_test_xfer storage_mutations verify_mutations
  worker_mutations
)
wf_label_ci_tests(mutation-b
  config_mutations diag_mutations preflight_mutations recovery_mutations
  release_mutations_test_archive release_mutations_test_archive_ui
  release_mutations_test_batch_ui release_mutations_test_batchexec
  release_mutations_test_batchplan release_mutations_test_batchworker_win
  release_mutations_test_bulkname release_mutations_test_candworker_win
  release_mutations_test_config release_mutations_test_confirm
  release_mutations_test_copy_source_faults
  release_mutations_test_copyengine_faults release_mutations_test_copyengine_win
  release_mutations_test_copyjournal_inventory release_mutations_test_dir
  release_mutations_test_edit_win release_mutations_test_editor
  release_mutations_test_esyntax release_mutations_test_extract_win
  release_mutations_test_fuzzy release_mutations_test_fuzzy_ui
  release_mutations_test_git release_mutations_test_git_edit
  release_mutations_test_hits_ui release_mutations_test_i18n
  release_mutations_test_integrity_faults release_mutations_test_integrity_win
  release_mutations_test_keymap release_mutations_test_layout
  release_mutations_test_name release_mutations_test_ntfsfacts
  release_mutations_test_open_ui release_mutations_test_path_bar
  release_mutations_test_preview_app release_mutations_test_preview_win
  release_mutations_test_recycle_faults release_mutations_test_savemodel
  release_mutations_test_searchworker_win release_mutations_test_sftpc
  release_mutations_test_sha256 release_mutations_test_slotfile
  release_mutations_test_startup release_mutations_test_syntax_core
  release_mutations_test_syntax_loader release_mutations_test_syntax_worker
  release_mutations_test_term_input release_mutations_test_terminal
  release_mutations_test_terminal_ui release_mutations_test_text
  release_mutations_test_vimkeys release_mutations_test_wslops
)
wf_label_ci_tests(mutation-state
  state_gate_mutations
)

# These probes require real WSL or an interactive desktop with readable process
# ancestry. Their SKIP is allowed by hosted CI and remains visible in results.
foreach(test IN ITEMS wsl_real lock lock_rename_e2e lock_copy_e2e
    release_mutations_test_lock state_gate_mutations)
  if(TEST "${test}")
    set_property(TEST "${test}" APPEND PROPERTY LABELS ci-host-optional)
  endif()
endforeach()
