project(
  'glitch-ide',
  ['c', 'cpp'],
  version: '0.4.0',
  default_options: ['c_std=gnu11', 'cpp_std=c++17', 'warning_level=2'],
)

sdl3 = dependency('sdl3', version: '>=3.4.0')
sdl3_ttf = dependency('sdl3-ttf')

# Third-party code: its warnings are not ours to fix.
miniz = static_library(
  'miniz',
  files(
    'third_party/miniz/miniz.c',
    'third_party/miniz/miniz_tdef.c',
    'third_party/miniz/miniz_tinfl.c',
    'third_party/miniz/miniz_zip.c',
  ),
  c_args: ['-Wno-unused-function', '-Wno-unused-parameter', '-Wno-sign-compare'],
  include_directories: include_directories('third_party/miniz'),
)

app_sources = files(
  'src/analysis.cpp',
  'src/archive.cpp',
  'src/toolchain.cpp',
  'src/analysis_window.cpp',
  'src/probe_window.cpp',
  'src/readiness.cpp',
  'src/readiness_window.cpp',
  'src/start_window.cpp',
  'src/problems_window.cpp',
  'src/search.cpp',
  'src/search_window.cpp',
  'src/flash_window.cpp',
  'src/monitor_window.cpp',
  'src/serial_monitor.cpp',
  'src/flash_window.cpp',
  'src/chip_window.cpp',
  'src/pinout.cpp',
  'src/pinout_window.cpp',
  'src/app.cpp',
  'src/editor_files.cpp',
  'src/app_navigation.cpp',
  'src/app_debug.cpp',
  'src/builder.cpp',
  'src/code_buffer.cpp',
  'src/code_editor.cpp',
  'src/compile_db.cpp',
  'src/debug_panel.cpp',
  'src/debug_session.cpp',
  'src/debug_view.cpp',
  'src/gdbmi.cpp',
  'src/proc.cpp',
  'src/diagnostics.cpp',
  'src/download.cpp',
  'src/esp_loader.cpp',
  'src/flash.cpp',
  'src/glob.cpp',
  'src/highlight.cpp',
  'src/job.cpp',
  'src/json.cpp',
  'src/lsp.cpp',
  'src/library.cpp',
  'src/library_window.cpp',
  'src/project.cpp',
  'src/minimal_project.cpp',
  'src/esp_image.cpp',
  'src/esp_build.cpp',
  'src/esp_errcodes.cpp',
  'src/kconfig.cpp',
  'src/kconfig_config.cpp',
  'src/kconfig_eval.cpp',
  'src/kconfig_header.cpp',
  'src/ldgen_fragments.cpp',
  'src/ldgen_generation.cpp',
  'src/esp_partition.cpp',
  'src/cmake_lite.cpp',
  'src/idf_components.cpp',
  'src/idf_units.cpp',
  'src/project_tree.cpp',
  'src/probe.cpp',
  'src/sdk.cpp',
  'src/sdk_files.cpp',
  'src/selftest.cpp',
  'src/svd.cpp',
  'src/svd_view.cpp',
  'src/svd_window.cpp',
  'src/settings_window.cpp',
  'src/settings.cpp',
  'src/target.cpp',
  'src/catalog.cpp',
  'src/target_check.cpp',
  'src/tools.cpp',
  'src/gui/ui.cpp',
  'src/gui/fontbook.cpp',
  'src/gui/window_state.cpp',
  'src/gui/dialogs.cpp',
  'src/gui/line_edit.cpp',
)

vendored = files('third_party/tinyfiledialogs/tinyfiledialogs.c')

deps = [sdl3, sdl3_ttf]
if host_machine.system() == 'windows'
  cc = meson.get_compiler('c')
  deps += [
    cc.find_library('comdlg32'),
    cc.find_library('ole32'),
  ]
endif

inc = include_directories('src', 'src/gui', 'third_party/tinyfiledialogs', 'third_party/miniz')

core_tests = executable(
  'core-test',
  'tests/core_test.cpp',
  'src/analysis.cpp',
  'src/archive.cpp',
  'src/builder.cpp',
  'src/compile_db.cpp',
  'src/debug_session.cpp',
  'src/debug_view.cpp',
  'src/diagnostics.cpp',
  'src/download.cpp',
  'src/gdbmi.cpp',
  'src/esp_loader.cpp',
  'src/flash.cpp',
  'src/glob.cpp',
  'src/job.cpp',
  'src/json.cpp',
  'src/lsp.cpp',
  'src/proc.cpp',
  'src/esp_efuse.cpp',
  'src/esp_image.cpp',
  'src/minimal_project.cpp',
  'src/probe.cpp',
  'src/readiness.cpp',
  'src/library.cpp',
  'src/search.cpp',
  'src/project.cpp',
  'src/sdk_files.cpp',
  'src/serial_monitor.cpp',
  'src/target.cpp',
  'src/pinout.cpp',
  'src/editor_files.cpp',
  'src/catalog.cpp',
  'src/target_check.cpp',
  'src/svd.cpp',
  'src/svd_view.cpp',
  'src/tools.cpp',
  'src/toolchain.cpp',
  include_directories: inc,
  link_with: miniz,
  cpp_args: [
    '-DSVD_FIXTURE_DIR="@0@/tests/fixtures/svd"'.format(meson.project_source_root()),
    '-DSDK_FILES_FIXTURE_DIR="@0@/tests/fixtures/sdk_files"'.format(meson.project_source_root()),
    '-DLSP_FIXTURE_DIR="@0@/tests/fixtures/lsp"'.format(meson.project_source_root()),
  ],
)
test('core', core_tests)

editor_tests = executable(
  'editor-test',
  'tests/editor_test.cpp',
  'src/code_buffer.cpp',
  'src/code_editor.cpp',
  'src/gui/ui.cpp',
  'src/highlight.cpp',
  dependencies: [sdl3, sdl3_ttf],
  include_directories: inc,
)
test('editor', editor_tests)

editor_files_tests = executable(
  'editor-files-test',
  'tests/editor_files_test.cpp',
  'src/editor_files.cpp',
  include_directories: inc,
)
test('editor-files', editor_files_tests)

# Replaces the Python interpreter for ESP-IDF's build (see src/idf_helper.cpp).
executable(
  'esp-idf-helper',
  'src/idf_helper.cpp',
  'src/json.cpp',
  'src/esp_image.cpp',
  'src/esp_partition.cpp',
  'src/esp_errcodes.cpp',
  'src/esp_efuse.cpp',
  'src/kconfig.cpp',
  'src/kconfig_config.cpp',
  'src/kconfig_eval.cpp',
  'src/kconfig_header.cpp',
  'src/ldgen_fragments.cpp',
  'src/ldgen_generation.cpp',
  include_directories: inc,
)

app_resources = []
if host_machine.system() == 'windows'
  app_resources = import('windows').compile_resources('packaging/windows/icon.rc',
    include_directories: include_directories('packaging/windows'),
    depend_files: files('packaging/windows/glitch-ide.ico'))
endif
install_data('packaging/glitch-ide.png', install_dir: get_option('datadir') / 'glitch-ide')

ide_exe = executable(
  'glitch-ide',
  'src/main.cpp',
  app_resources,
  app_sources,
  vendored,
  link_with: miniz,
  dependencies: deps,
  include_directories: inc,
  cpp_args: ['-DPROJECT_SOURCE_DIR="@0@"'.format(meson.project_source_root())],
  win_subsystem: 'windows',
  install: true,
)

lsp_tests = executable(
  'lsp-test',
  'tests/lsp_test.cpp',
  'src/lsp.cpp', 'src/proc.cpp', 'src/json.cpp',
  dependencies: dependency('threads'),
  include_directories: inc,
)
test('lsp', lsp_tests)

navigation_tests = executable(
  'navigation-test', 'tests/navigation_test.cpp',
  objects: ide_exe.extract_objects(app_sources, vendored),
  link_with: miniz,
  dependencies: deps,
  include_directories: inc,
)
test('navigation', navigation_tests, args: [meson.project_source_root()],
     env: ['SDL_VIDEO_DRIVER=offscreen', 'SDL_RENDER_DRIVER=software'])

# Данные IDE: find_repo() в src/main.cpp ищет их в <prefix>/share/glitch-ide.
data_dir = get_option('datadir') / 'glitch-ide'
install_subdir('targets', install_dir: data_dir)
install_subdir('tools', install_dir: data_dir)
install_subdir('templates', install_dir: data_dir)
install_subdir('fonts', install_dir: data_dir)

if host_machine.system() == 'linux'
  install_data(
    'packaging/linux/glitch-ide.desktop',
    install_dir: get_option('datadir') / 'applications',
  )
  install_data(
    'packaging/linux/glitch-ide.svg',
    install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps',
  )
  install_data(
    'packaging/linux/glitch-ide-mime.xml',
    install_dir: get_option('datadir') / 'mime' / 'packages',
  )
endif
