# The FSVR plug-in: fsvrLib behind the Hollow GUI (hollow/), whose skin is skin/. Every format lands in
# bin/<format> (hollow_add_plugin's BIN). The processor never models synthesis; see plugin.cpp.
include(FetchContent)
# Import Audio's decoders, both public domain: dr_wav (WAV, AIFF) and dr_mp3, and stb_vorbis.
FetchContent_Declare(dr_libs URL https://github.com/mackron/dr_libs/archive/dfe8377631000664666519fdb83da193fd8037f4.tar.gz)
FetchContent_Declare(stb URL https://github.com/nothings/stb/archive/2c980bb59875b0d32144a71867fbdebb2f77cd20.tar.gz)
# The patch library's catalog (catalog.cpp): SQLite's amalgamation, public domain, with its full-text search.
FetchContent_Declare(sqlite3 URL https://www.sqlite.org/2026/sqlite-amalgamation-3530400.zip)
FetchContent_MakeAvailable(dr_libs stb sqlite3)
add_library(fsvr_sqlite3 STATIC "${sqlite3_SOURCE_DIR}/sqlite3.c")
target_include_directories(fsvr_sqlite3 PUBLIC "${sqlite3_SOURCE_DIR}")
target_compile_definitions(fsvr_sqlite3 PRIVATE SQLITE_ENABLE_FTS5 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0 SQLITE_THREADSAFE=1)
set_target_properties(fsvr_sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(UNIX)
  find_package(Threads REQUIRED)
  target_link_libraries(fsvr_sqlite3 PUBLIC Threads::Threads)
endif()
# The catalog runs the patch library's own SQL, synp/sql/schema.sql and the named statements of catalog.sql, built
# into synp_sql.h, which is made again when either file changes.
file(READ "${PROJECT_SOURCE_DIR}/synp/sql/schema.sql" SYNP_SCHEMA_SQL)
file(READ "${PROJECT_SOURCE_DIR}/synp/sql/catalog.sql" SYNP_CATALOG_SQL)
configure_file(synp_sql.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/synp_sql.h" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/synp/sql/schema.sql" "${PROJECT_SOURCE_DIR}/synp/sql/catalog.sql")

# The factory banks: 1408 voices, 384 performances and 90 Fseqs, packed out of presets/ by
# tools/make_presets_blob.py (generated/README.md); then the read-only Bonus and Templates banks, written into
# presets/ by tools/extract_bonus.py and tools/make_templates.py.
hollow_embed_files("${CMAKE_CURRENT_BINARY_DIR}/factory.cpp" kFactoryFiles kFactoryFileCount FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fs1r_presets.syx"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fs1r_performances.syx"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fs1r_fseqs.syx"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/contributors.txt"
    "${PROJECT_SOURCE_DIR}/presets/bonus/1_Best_of_DX.syx"
    "${PROJECT_SOURCE_DIR}/presets/bonus/2_Popular.syx"
    "${PROJECT_SOURCE_DIR}/presets/bonus/3_Cyber.syx"
    "${PROJECT_SOURCE_DIR}/presets/bonus/4_WX5.syx"
    "${PROJECT_SOURCE_DIR}/presets/templates.syx")

hollow_add_plugin(fsvr
  NAME "FSVR"
  SKIN "${CMAKE_CURRENT_SOURCE_DIR}/skin"
  SOURCES plugin.cpp library.cpp patchfile.cpp catalog.cpp library_catalog.cpp audio_decode.cpp audio_fseq.cpp "${CMAKE_CURRENT_BINARY_DIR}/factory.cpp"
  BUNDLE_ID studio.musica.fsvr
  VERSION ${PROJECT_VERSION}
  VENDOR musica.studio
  AU_MANUFACTURER Msst
  AU_SUBTYPE Fsvr
  WINDOWS_ICON "${PROJECT_SOURCE_DIR}/icon.ico"
  MACOS_ICON "${PROJECT_SOURCE_DIR}/icon.icns"
  BIN "${FSVR_BIN}")

# The license and the notices go beside each format in bin/, so every per-format zip carries them, named for
# FSVR so they never collide with another vendor's files in a shared plug-in folder. The installer packs only
# the plug-ins themselves and shows the license as a step of its own. The folders are hollow_add_plugin's.
set(fsvr_vst2_dir VST2)
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(fsvr_vst2_dir "VST2 32-bit and DXi")
endif()
foreach(pair "clap|CLAP" "vst3|VST3" "auv2|AU" "standalone|Standalone" "vst2|${fsvr_vst2_dir}")
  string(REPLACE "|" ";" pair "${pair}")
  list(GET pair 0 t)
  list(GET pair 1 dir)
  if(TARGET fsvr_${t})
    add_custom_command(TARGET fsvr_${t} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${FSVR_BIN}/${dir}"
      COMMAND "${CMAKE_COMMAND}" -E copy "${PROJECT_SOURCE_DIR}/LICENSE" "${FSVR_BIN}/${dir}/FSVR-LICENSE.txt"
      COMMAND "${CMAKE_COMMAND}" -E copy "${PROJECT_SOURCE_DIR}/NOTICE.md" "${FSVR_BIN}/${dir}/FSVR-NOTICE.md"
      VERBATIM)
  endif()
endforeach()

target_link_libraries(fsvr_lib PRIVATE fsvrLib fsvr_sqlite3)
target_compile_definitions(fsvr_lib PRIVATE FSVR_VERSION="${PROJECT_VERSION}")
target_include_directories(fsvr_lib PRIVATE "${dr_libs_SOURCE_DIR}" "${stb_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(WIN32)
  target_link_libraries(fsvr_lib PRIVATE mfplat mfreadwrite mfuuid ole32 shell32)
elseif(APPLE)
  target_link_libraries(fsvr_lib PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
endif()

# The processor's own check: banks, the sysex round trip, morph, Import Audio (tests/check_plugin.cpp).
add_executable(check_plugin "${PROJECT_SOURCE_DIR}/tests/check_plugin.cpp")
target_link_libraries(check_plugin PRIVATE fsvr_lib fsvr_sqlite3)
target_include_directories(check_plugin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/src")
set_target_properties(check_plugin PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
add_test(NAME plugin COMMAND check_plugin)

# The editor's own check: the skin and the processor driven through a windowless Gui (tests/check_gui.cpp).
add_executable(check_gui "${PROJECT_SOURCE_DIR}/tests/check_gui.cpp")
target_link_libraries(check_gui PRIVATE fsvr_lib)
target_include_directories(check_gui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(check_gui PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
add_test(NAME gui COMMAND check_gui)

# The patch library's conformance runner (the top level's synp test) builds the catalog's vectors too, with catalog.cpp.
target_sources(synp_conformance PRIVATE catalog.cpp)
target_link_libraries(synp_conformance PRIVATE fsvr_sqlite3)
target_include_directories(synp_conformance PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(synp_conformance PRIVATE FSVR_SYNP_CATALOG)
