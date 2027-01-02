cmake_minimum_required(VERSION 3.16)

set(DRYDOCK_STANDALONE "" CACHE STRING "Local contributor build (rewrite), empty for the family build")
if(DRYDOCK_STANDALONE STREQUAL "")
  # These tools RUN on 10.9 -- they are the thing being ported, not a cross-built
  # artifact -- so the deployment target and architecture are the product, not a
  # packaging detail. One arch per configure: x86_64 at 10.9, or arm64 at 11.0
  # (arm64 has no 10.9); the .pkg merges the two.
  set(CMAKE_OSX_ARCHITECTURES x86_64 CACHE STRING "one arch per configure: x86_64 or arm64")
  if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0 CACHE STRING "arm64's floor")
  else()
    set(CMAKE_OSX_DEPLOYMENT_TARGET 10.9 CACHE STRING "runs on 10.9")
  endif()
elseif(NOT DRYDOCK_STANDALONE STREQUAL "rewrite")
  message(FATAL_ERROR "DRYDOCK_STANDALONE supports only rewrite. Leave it unset for the family build.")
endif()

# Versioning: this repo is its OWN upstream -- but not in mavericks-ed25519's
# sense. ed25519 is a PORT: date-versioned, `<date>-mavericks.N`, where the
# -mavericks.N counts this family's repackagings of someone else's ed25519
# release. This repo has no someone-else -- the thing it exists to port is
# itself -- so there is no external upstream to repackage and no -mavericks.N
# axis to carry. The right analogue is mavericks-porthole: a self-upstream repo
# drops the -mavericks suffix and versions itself directly.
#
# Semver (X.Y.Z), not a date: this product's user-visible surface is a CLI
# grammar that consumers probe -- `--capabilities` exists precisely so a wrapper
# and the tool need not move in lockstep -- and that grammar is about to change
# materially. A date says when; semver says whether your script still runs.
#
# A release's version is derived, never chosen: release.yml writes the one
# shipyard's release-version.sh derives to VERSION (gitignored) before it
# configures. A build without one reports UPSTREAM_VERSION, which no release
# reads or bumps.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
  set(DRYDOCK_VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
else()
  set(DRYDOCK_VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/UPSTREAM_VERSION")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DRYDOCK_VERSION_FILE}")
file(STRINGS "${DRYDOCK_VERSION_FILE}" MAVERICKS_VERSION LIMIT_COUNT 1)
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" MAVERICKS_VERSION_NUMERIC "${MAVERICKS_VERSION}")

project(Drydock VERSION ${MAVERICKS_VERSION_NUMERIC} LANGUAGES C)

if(DRYDOCK_STANDALONE STREQUAL "rewrite")
  include(cmake/Standalone.cmake)
  return()
endif()

# MavericksShipyard, not MavericksSharedCMake: shipyard ships
# MavericksShipyardConfig.cmake, and the family is mid-rename (six local repos
# still ask for the old name, six for the new). New repos take the new one.
find_package(MavericksShipyard REQUIRED)
if(APPLE)
  include(Mavericks)             # AppleClang gate + build conventions
  include(MavericksMode)         # mavericks on a 10.9.x host, modern elsewhere
  include(MavericksCompatGuard)  # assert every shipped binary is 10.9-safe

  mavericks_build_mode(MAVERICKS_MODE)
  message(STATUS "Drydock ${MAVERICKS_VERSION}: build mode ${MAVERICKS_MODE}")
else()
  include(MavericksFetch)
  mavericks_fetch_sdk(DRYDOCK_MACH_SDK ARCH x86_64)
  set(DRYDOCK_MACH_HEADERS "${CMAKE_BINARY_DIR}/mach-headers")
  foreach(h mach-o/loader.h mach-o/fat.h mach-o/nlist.h mach-o/reloc.h mach-o/x86_64/reloc.h mach-o/stab.h
            mach-o/compact_unwind_encoding.h mach/machine.h mach/vm_prot.h)
    get_filename_component(d "${h}" DIRECTORY)
    file(COPY "${DRYDOCK_MACH_SDK}/usr/include/${h}" DESTINATION "${DRYDOCK_MACH_HEADERS}/${d}")
  endforeach()
  include_directories(BEFORE "${CMAKE_CURRENT_SOURCE_DIR}/linux/include" "${DRYDOCK_MACH_HEADERS}")
  message(STATUS "Drydock ${MAVERICKS_VERSION}: a Linux build, Mach-O definitions from ${DRYDOCK_MACH_SDK}")
endif()

include(cmake/Rewrite.cmake)

set(DRYDOCK_JANSSON_PIN "${CMAKE_CURRENT_SOURCE_DIR}/components/jansson/version")
file(STRINGS "${DRYDOCK_JANSSON_PIN}" DRYDOCK_JANSSON_PIN_LINES REGEX "^(REPO|DIGEST|SHA256)=")
foreach(l IN LISTS DRYDOCK_JANSSON_PIN_LINES)
  string(REGEX REPLACE "^([A-Z0-9]+)=(.*)$" "\\1" k "${l}")
  string(REGEX REPLACE "^([A-Z0-9]+)=(.*)$" "\\2" v "${l}")
  set(DRYDOCK_JANSSON_${k} "${v}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DRYDOCK_JANSSON_PIN}")
# platform: the tree's path names its commit, so a bump compiles fresh objects; the tarball's mtimes are the
# commit's, older than any object built before, and a fixed path would leave Make keeping the old ones.
set(DRYDOCK_JANSSON_SOURCE_DIR "${CMAKE_CURRENT_BINARY_DIR}/jansson-${DRYDOCK_JANSSON_DIGEST}")
execute_process(COMMAND sh "${MavericksShipyard_SCRIPTS}/fetch_pinned_source.sh" "${DRYDOCK_JANSSON_REPO}"
    "${DRYDOCK_JANSSON_DIGEST}" "${DRYDOCK_JANSSON_SHA256}" "${DRYDOCK_JANSSON_SOURCE_DIR}"
  ERROR_VARIABLE DRYDOCK_JANSSON_ERR RESULT_VARIABLE DRYDOCK_JANSSON_RC)
if(NOT DRYDOCK_JANSSON_RC EQUAL 0 OR NOT EXISTS "${DRYDOCK_JANSSON_SOURCE_DIR}/src/jansson.h")
  message(FATAL_ERROR "drydock-objc parses JSON with the Jansson pinned in components/jansson/version "
    "(REPO '${DRYDOCK_JANSSON_REPO}', DIGEST '${DRYDOCK_JANSSON_DIGEST}', SHA256 '${DRYDOCK_JANSSON_SHA256}'): "
    "fetch_pinned_source.sh exited ${DRYDOCK_JANSSON_RC} and said: ${DRYDOCK_JANSSON_ERR}")
endif()
message(STATUS "Drydock: Jansson ${DRYDOCK_JANSSON_DIGEST} in ${DRYDOCK_JANSSON_SOURCE_DIR}")
set(DRYDOCK_JANSSON_SOURCES)
foreach(m dump error hashtable hashtable_seed load memory pack_unpack strbuffer strconv utf value version)
  list(APPEND DRYDOCK_JANSSON_SOURCES "${DRYDOCK_JANSSON_SOURCE_DIR}/src/${m}.c")
endforeach()
add_library(drydock_jansson OBJECT ${DRYDOCK_JANSSON_SOURCES})
target_include_directories(drydock_jansson PUBLIC "${DRYDOCK_JANSSON_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/jansson")
target_compile_definitions(drydock_jansson PRIVATE HAVE_CONFIG_H)
set_target_properties(drydock_jansson PROPERTIES C_STANDARD 99)
target_compile_options(drydock_jansson PRIVATE -O2 -w)
if(NOT APPLE)
  # platform: Jansson defines _GNU_SOURCE, which from glibc 2.38 binds strtoll to __isoc23_strtoll, above the
  # archive's 2.34 floor. Reading glibc's features.h first, before that define, fixes the feature set as
  # drydock-macho-rewrite's: C99 with POSIX 2008, no C23. Jansson parses integers in base 10, where both agree.
  target_compile_options(drydock_jansson PRIVATE "SHELL:-include features.h")
endif()
install(FILES "${DRYDOCK_JANSSON_SOURCE_DIR}/LICENSE" DESTINATION share/doc/drydock RENAME LICENSE-jansson)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/utf8proc/LICENSE.md" DESTINATION share/doc/drydock RENAME LICENSE-utf8proc)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/lexbor/LICENSE" DESTINATION share/doc/drydock RENAME LICENSE-lexbor)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/lexbor/NOTICE" DESTINATION share/doc/drydock RENAME NOTICE-lexbor)

add_executable(objc-jansson-driver tests/objc/fixtures/jansson-driver.c)
set_target_properties(objc-jansson-driver PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(objc-jansson-driver PRIVATE -O2 -Wall)
target_link_libraries(objc-jansson-driver PRIVATE drydock_jansson)

# drydock-objc: the Objective-C send analyzer imported from shipyard
# (PROVENANCE.md). Its front end, src/objc/main.c, is C on Jansson (json.c) and
# builds on every host; main.c's main
# becomes objc_compat_main on its own compile line alone, and cli/drydock-objc.c
# dispatches to it. The flags are the ones shipyard's objc-compat-build.sh used
# (-std=c99 -O2 -Wall), plus the receipt tool's identity, which
# source-evidence.c requires a receipt's `tool` line to equal.
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/tools/objc-source-inventory.c" OBJC_SOURCE_INVENTORY_SHA256)
set(DRYDOCK_OBJC_SOURCES)
foreach(m x86 tail-taint macho-reader binding demangle-v0 reference report classify method-self source-evidence source-hash refresh overlay provider linkmap attest regexec json dwarf-info dsym)
  list(APPEND DRYDOCK_OBJC_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/${m}.c")
endforeach()

# The analyzer's identity, which every report carries in its inputs: the
# release version plus the first 16 hex of a SHA-256 over the bytes
# objc-compat-build.sh's sources() hashed, in its order, with its first line
# (the Drydock pin's commit) replaced by drydock-VERSION, since the reader core
# is now this tree's own: "analyzer", the modules, report.h, demangle-v0.h, linkmap.h, attest.h, x86.h, tail-taint.h, regexec.h, json.h, refresh.h, overlay.h, dwarf-info.h, dwarf-rd.h, main.c, the
# receipt tool, the thirteen reader-core modules it named, then every src/*.h in
# byte order (file(GLOB) sorts byte-wise in any locale, as LC_ALL=C did for
# sources()), then the Jansson pin and its jansson_config.h (the parser's depth limit). Each file is a configure dependency, so an edit reconfigures and
# the identity follows it.
set(DRYDOCK_OBJC_ID_FILES ${DRYDOCK_OBJC_SOURCES}
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/report.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/demangle-v0.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/linkmap.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/attest.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/x86.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/tail-taint.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/regexec.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/json.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/refresh.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/overlay.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/dwarf-info.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/dwarf-rd.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/objc/main.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/objc-source-inventory.c")
foreach(m image fat x86len ordinals uleb rebase objc_meth arch_names grow exports hdrref linkedit trie)
  list(APPEND DRYDOCK_OBJC_ID_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/${m}.c")
endforeach()
file(GLOB DRYDOCK_CORE_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h")
list(APPEND DRYDOCK_OBJC_ID_FILES ${DRYDOCK_CORE_HEADERS} "${DRYDOCK_JANSSON_PIN}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/jansson/jansson_config.h")
set(DRYDOCK_OBJC_ID_INPUT "${CMAKE_CURRENT_BINARY_DIR}/drydock-objc-id-input")
file(WRITE "${DRYDOCK_OBJC_ID_INPUT}" "drydock-${MAVERICKS_VERSION}\nanalyzer\n")
foreach(f IN LISTS DRYDOCK_OBJC_ID_FILES)
  file(READ "${f}" DRYDOCK_OBJC_ID_CHUNK)
  file(APPEND "${DRYDOCK_OBJC_ID_INPUT}" "${DRYDOCK_OBJC_ID_CHUNK}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DRYDOCK_OBJC_ID_FILES})
file(SHA256 "${DRYDOCK_OBJC_ID_INPUT}" DRYDOCK_OBJC_ID_SHA256)
string(SUBSTRING "${DRYDOCK_OBJC_ID_SHA256}" 0 16 DRYDOCK_OBJC_ID_HEX)
set(DRYDOCK_OBJC_ANALYZER_ID "drydock-${MAVERICKS_VERSION}-objc-src-${DRYDOCK_OBJC_ID_HEX}")
message(STATUS "Drydock: drydock-objc analyzer id ${DRYDOCK_OBJC_ANALYZER_ID}")

# drydock-objc receipt, on every host: tools/objc-source-inventory.c, unchanged
# but for -Dmain=objc_source_inventory_main on its own compile line, beside
# src/objc/libclang_shim.c, which defines the clang_* functions it calls and
# loads libclang at run time. Only the pinned clang22's clang-c headers are
# needed to build them, copied from it at configure time; nothing is linked.
set(DRYDOCK_OBJC_CLANG_PIN "${CMAKE_CURRENT_SOURCE_DIR}/components/objc-receipt-clang")
if(NOT APPLE AND NOT EXISTS "${DRYDOCK_OBJC_CLANG_PIN}/linux-sha256")
  message(FATAL_ERROR "drydock-objc receipt needs the pinned clang22's clang-c headers, and on Linux "
    "fetch_clang22.sh takes them from its linux-x86_64 archive, verified against "
    "components/objc-receipt-clang/linux-sha256 -- which does not exist. Copy that archive's line "
    "from the pinned release's SHA256SUMS into it (a release whose Linux archive carries libclang.so).")
endif()
execute_process(COMMAND sh "${MavericksShipyard_SCRIPTS}/fetch_clang22.sh" "${DRYDOCK_OBJC_CLANG_PIN}"
  OUTPUT_VARIABLE DRYDOCK_OBJC_CLANG OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_VARIABLE DRYDOCK_OBJC_CLANG_ERR RESULT_VARIABLE DRYDOCK_OBJC_CLANG_RC)
if(NOT DRYDOCK_OBJC_CLANG_RC EQUAL 0 OR NOT EXISTS "${DRYDOCK_OBJC_CLANG}/include/clang-c/Index.h")
  message(FATAL_ERROR "drydock-objc receipt needs the pinned clang22's clang-c headers: "
    "fetch_clang22.sh ${DRYDOCK_OBJC_CLANG_PIN} exited ${DRYDOCK_OBJC_CLANG_RC} with "
    "'${DRYDOCK_OBJC_CLANG}' and said: ${DRYDOCK_OBJC_CLANG_ERR}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DRYDOCK_OBJC_CLANG_PIN}/version")
set(DRYDOCK_OBJC_CLANG_HEADERS "${CMAKE_CURRENT_BINARY_DIR}/libclang-headers")
file(REMOVE_RECURSE "${DRYDOCK_OBJC_CLANG_HEADERS}")
file(COPY "${DRYDOCK_OBJC_CLANG}/include/clang-c" DESTINATION "${DRYDOCK_OBJC_CLANG_HEADERS}")
message(STATUS "Drydock: drydock-objc receipt builds against ${DRYDOCK_OBJC_CLANG}/include/clang-c")
# spec: src/objc/report.h objc_rt_method -- a floor method lookup takes a resolved class definition, and a bare class
#       name in its place is an error, not a warning, in the analyzer core and drydock-objc's own sources (the receipt
#       objects already build with -Werror, as shipyard's tool did).
# platform: a compiler that does not know the warning (gcc before 5, as on Snow Leopard) builds without the check.
include(CheckCCompilerFlag)
check_c_compiler_flag(-Werror=incompatible-pointer-types DRYDOCK_HAVE_POINTER_CHECK)
set(DRYDOCK_POINTER_CHECK)
if(DRYDOCK_HAVE_POINTER_CHECK)
  set(DRYDOCK_POINTER_CHECK -Werror=incompatible-pointer-types)
endif()
add_library(drydock_objc_receipt OBJECT src/objc/libclang_shim.c tools/objc-source-inventory.c)
set_source_files_properties(tools/objc-source-inventory.c PROPERTIES COMPILE_DEFINITIONS main=objc_source_inventory_main)
target_include_directories(drydock_objc_receipt PRIVATE "${DRYDOCK_OBJC_CLANG_HEADERS}" src/objc)
set_target_properties(drydock_objc_receipt PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
# spec: shipyard's scripts/objc-source-inventory.sh -- the warnings it built the tool with.
target_compile_options(drydock_objc_receipt PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  # platform: tools/objc-source-inventory.c is byte-locked (its hash is the receipt's identity), so a warning a
  # newer gcc on a non-Apple host raises in it cannot be fixed in the source: it stays -Wall -Wextra there, and
  # only -Werror is dropped, for that one source. The shim and the CLI keep -Werror everywhere.
  set_source_files_properties(tools/objc-source-inventory.c PROPERTIES COMPILE_OPTIONS -Wno-error)
  # platform: glibc declares vasprintf only under _GNU_SOURCE, which the tool's own _XOPEN_SOURCE 700 does not
  # imply; the byte-locked source cannot define it, so its compile line does (as shipyard's build did, fac5b3c).
  # The shim and the CLI call only POSIX functions that _XOPEN_SOURCE 700 declares, and need nothing more.
  set_property(SOURCE tools/objc-source-inventory.c APPEND PROPERTY COMPILE_DEFINITIONS _GNU_SOURCE)
endif()
# The CLI is ours to fix, so it holds the same warnings as the shim, on every host.
set_source_files_properties(cli/drydock-objc.c PROPERTIES COMPILE_OPTIONS "-Wextra;-Werror")

# The analyzer modules, shared by drydock-objc and the test harnesses, on every host.
add_library(drydock_objc_core OBJECT ${DRYDOCK_OBJC_SOURCES})
target_include_directories(drydock_objc_core PRIVATE src/objc src)
target_compile_definitions(drydock_objc_core PRIVATE OBJC_SOURCE_INVENTORY_SHA256="${OBJC_SOURCE_INVENTORY_SHA256}")
set_target_properties(drydock_objc_core PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_objc_core PRIVATE -O2 -Wall ${DRYDOCK_POINTER_CHECK})
target_link_libraries(drydock_objc_core PRIVATE drydock_jansson)
if(NOT APPLE)
  # platform: under -std=c99 glibc hides POSIX's strdup and fileno, which a Mac's headers show anyway.
  target_compile_definitions(drydock_objc_core PRIVATE _XOPEN_SOURCE=700)
endif()

# Test tools, never installed: the reader/binding harness (objc-compat-build.sh --reader-driver), the
# registration executor's (objc-regexec-test.sh), the argument-register one (objc-arity-test.sh), the v0
# demangler's (objc-resolve-test.sh), json.c's (objc-json-test.sh), the line-row order's (objc-line-order-test.sh) and the
# .dSYM inline map's (objc-inline-map-test.sh) and an overlay's public declarations' (objc-overlay-test.sh).
foreach(d reader regexec arity demangle json lines inline overlay)
  add_executable(objc-${d}-driver tests/objc/fixtures/${d}-driver.c $<TARGET_OBJECTS:drydock_objc_core>)
  target_include_directories(objc-${d}-driver PRIVATE src/objc)
  set_target_properties(objc-${d}-driver PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
  target_compile_options(objc-${d}-driver PRIVATE -O2 -Wall)
  target_link_libraries(objc-${d}-driver PRIVATE drydockcore drydock_jansson)
  if(NOT APPLE)
    target_compile_definitions(objc-${d}-driver PRIVATE _XOPEN_SOURCE=700)
  endif()
endforeach()

file(GLOB DRYDOCK_RESOURCES_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/resources/*.c")
add_library(drydock_resources_core OBJECT ${DRYDOCK_RESOURCES_SOURCES})
target_include_directories(drydock_resources_core PRIVATE src/resources src/objc)
set_target_properties(drydock_resources_core PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_resources_core PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(drydock_resources_core PRIVATE _XOPEN_SOURCE=700)
endif()
foreach(d graph chains rez bplist keyed)
  add_executable(resources-${d}-driver tests/resources/fixtures/${d}-driver.c $<TARGET_OBJECTS:drydock_resources_core>
                 $<TARGET_OBJECTS:drydock_objc_core>)
  target_include_directories(resources-${d}-driver PRIVATE src/resources)
  set_target_properties(resources-${d}-driver PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
  target_compile_options(resources-${d}-driver PRIVATE -O2 -Wall -Wextra -Werror)
  target_link_libraries(resources-${d}-driver PRIVATE drydockcore drydock_jansson)
  if(NOT APPLE)
    target_compile_definitions(resources-${d}-driver PRIVATE _XOPEN_SOURCE=700)
  endif()
endforeach()

add_executable(drydock-objc cli/drydock-objc.c src/objc/main.c $<TARGET_OBJECTS:drydock_objc_core>
  $<TARGET_OBJECTS:drydock_objc_receipt>)
set_source_files_properties(src/objc/main.c PROPERTIES COMPILE_DEFINITIONS main=objc_compat_main)
if(NOT APPLE)
  # platform: under -std=c99 glibc hides POSIX's strdup, realpath and fsync, which a Mac's headers show anyway.
  set_property(SOURCE src/objc/main.c APPEND PROPERTY COMPILE_DEFINITIONS _XOPEN_SOURCE=700)
endif()
target_include_directories(drydock-objc PRIVATE src/objc)
target_compile_definitions(drydock-objc PRIVATE
  OBJC_SOURCE_INVENTORY_SHA256="${OBJC_SOURCE_INVENTORY_SHA256}"
  DRYDOCK_OBJC_ANALYZER_ID="${DRYDOCK_OBJC_ANALYZER_ID}")
set_target_properties(drydock-objc PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-objc PRIVATE -O2 -Wall ${DRYDOCK_POINTER_CHECK})
target_link_libraries(drydock-objc PRIVATE drydockcore drydock_jansson ${CMAKE_DL_LIBS})
if(APPLE)
  mavericks_assert_binary_compatible(drydock-objc)
endif()

add_executable(drydock-resources cli/drydock-resources.c $<TARGET_OBJECTS:drydock_resources_core>
  $<TARGET_OBJECTS:drydock_objc_core>)
target_include_directories(drydock-resources PRIVATE src/resources)
set_target_properties(drydock-resources PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-resources PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(drydock-resources PRIVATE DRYDOCK_RESOURCES_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(drydock-resources PRIVATE drydockcore drydock_jansson ${CMAKE_DL_LIBS})
if(APPLE)
  mavericks_assert_binary_compatible(drydock-resources)
endif()

# drydock-xcode: Xcode projects. Its plist reader lives in src/resources, which drydock-resources will reuse.
add_executable(drydock-xcode cli/drydock-xcode.c src/xcode/plist_dump.c src/xcode/pbxproj.c src/xcode/write_inputs.c
  src/xcode/write_export.c src/xcode/nsorder.c src/xcode/xcconfig.c src/xcode/settings.c src/xcode/defaults.c src/xcode/flags.c
  src/xcode/hmap.c src/xcode/describe.c src/xcode/refusals.c src/atomic_write.c
  src/resources/asciiplist.c src/resources/bplist.c)
target_include_directories(drydock-xcode PRIVATE src src/resources src/xcode)
set_target_properties(drydock-xcode PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-xcode PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(drydock-xcode PRIVATE _XOPEN_SOURCE=700)
endif()
if(APPLE)
  mavericks_assert_binary_compatible(drydock-xcode)
endif()

# drydock-verdict: whether an input runs on 10.9, from the walker's members (--walk lists them).
add_library(drydock_verdict_core OBJECT src/verdict/jcs.c src/verdict/finding.c src/verdict/inventory.c
  src/verdict/report.c src/verdict/check_arch.c src/verdict/check_examined.c src/verdict/check_image.c
  src/verdict/lookup.c src/verdict/recaulk.c src/verdict/check_loads.c src/verdict/check_runtimes.c
  src/verdict/child.c)
target_include_directories(drydock_verdict_core PRIVATE src)
set_target_properties(drydock_verdict_core PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_verdict_core PRIVATE -O2 -Wall -Wextra -Werror)
# Check 8 runs drydock-objc's analyzer, src/objc/main.c as objc_compat_main, built as drydock-objc builds it.
add_library(drydock_objc_main OBJECT src/objc/main.c)
target_include_directories(drydock_objc_main PRIVATE src/objc)
target_compile_definitions(drydock_objc_main PRIVATE
  OBJC_SOURCE_INVENTORY_SHA256="${OBJC_SOURCE_INVENTORY_SHA256}"
  DRYDOCK_OBJC_ANALYZER_ID="${DRYDOCK_OBJC_ANALYZER_ID}")
set_target_properties(drydock_objc_main PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_objc_main PRIVATE -O2 -Wall ${DRYDOCK_POINTER_CHECK})
target_link_libraries(drydock_objc_main PRIVATE drydock_jansson)
add_library(drydock_verdict_objc OBJECT src/verdict/check_objc.c)
target_include_directories(drydock_verdict_objc PRIVATE src)
target_compile_definitions(drydock_verdict_objc PRIVATE DRYDOCK_OBJC_ANALYZER_ID="${DRYDOCK_OBJC_ANALYZER_ID}")
set_target_properties(drydock_verdict_objc PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_verdict_objc PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(drydock_verdict_objc PRIVATE drydock_jansson)
# Info.plist, nibs, Assets.car and Electron; nibs through drydock-resources' own main, compiled a second time as
# resources_main for a forked child.
add_library(drydock_verdict_members OBJECT src/verdict/plist.c src/verdict/xmlplist.c src/verdict/check_members.c
  src/verdict/check_electron.c src/verdict/run.c)
target_include_directories(drydock_verdict_members PRIVATE src src/resources)
set_target_properties(drydock_verdict_members PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_verdict_members PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(drydock_verdict_members PRIVATE DRYDOCK_VERDICT_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(drydock_verdict_members PRIVATE drydock_jansson)
add_library(drydock_resources_main OBJECT cli/drydock-resources.c)
target_include_directories(drydock_resources_main PRIVATE src/resources)
set_target_properties(drydock_resources_main PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_resources_main PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(drydock_resources_main PRIVATE main=resources_main DRYDOCK_RESOURCES_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(drydock_resources_main PRIVATE drydockcore drydock_jansson)
set(DRYDOCK_VERDICT_LIBS drydock_verdict_core drydock_verdict_objc drydock_verdict_members drydock_resources_main
  drydock_resources_core drydock_objc_main drydock_objc_core drydock_jansson drydockcore ${CMAKE_DL_LIBS})
add_executable(drydock-verdict cli/drydock-verdict.c)
set_target_properties(drydock-verdict PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-verdict PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(drydock-verdict PRIVATE DRYDOCK_VERDICT_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(drydock-verdict PRIVATE ${DRYDOCK_VERDICT_LIBS})
if(APPLE)
  mavericks_assert_binary_compatible(drydock-verdict)
endif()

# Recaulk's pinned interface content, reference/electron/, and the names it says are one on a Mac's disk; and what
# an Electron framework's bytes say of it.
add_library(drydock_electron_core OBJECT src/electron/content.c src/electron/hfsname.c src/electron/framework.c
  src/electron/addon.c)
target_include_directories(drydock_electron_core PRIVATE src)
set_target_properties(drydock_electron_core PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_electron_core PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(drydock_electron_core PRIVATE drydock_jansson)
if(NOT APPLE)
  target_compile_definitions(drydock_electron_core PRIVATE _XOPEN_SOURCE=700)
endif()

# drydock-electron: what an Electron app is, and what stands in the way of converting it.
set(DRYDOCK_ELECTRON_USES src/electron/main_graph.c src/electron/graph.c
  src/electron/js_adapter.c src/electron/graph_report_ea.c
  src/electron/options.c src/electron/window_evidence.c
  src/electron/app_records.c src/electron/uses.c src/electron/uses_json.c src/electron/uses_runner.c
  src/electron/findings.c src/electron/classes.c src/electron/defaults.c src/electron/match.c)
add_library(drydock_electron_app OBJECT ${DRYDOCK_ELECTRON_USES} src/electron/tree.c src/electron/payload.c src/electron/javascript.c
  src/electron/javascript_read.c src/electron/analyze.c
  src/electron/report.c)
target_include_directories(drydock_electron_app PRIVATE src)
set_target_properties(drydock_electron_app PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock_electron_app PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(drydock_electron_app PRIVATE drydock_jansson)
if(NOT APPLE)
  target_compile_definitions(drydock_electron_app PRIVATE _XOPEN_SOURCE=700)
endif()
set(DRYDOCK_ELECTRON_LIBS drydock_electron_app drydock_electron_core ${DRYDOCK_VERDICT_LIBS})
add_executable(drydock-electron cli/drydock-electron.c)
target_include_directories(drydock-electron PRIVATE src)
set_target_properties(drydock-electron PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-electron PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(drydock-electron PRIVATE DRYDOCK_ELECTRON_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(drydock-electron PRIVATE ${DRYDOCK_ELECTRON_LIBS})
if(APPLE)
  mavericks_assert_binary_compatible(drydock-electron)
endif()

# drydock-patch: hash-verified same-size patches to Apple system Mach-O files, from manifests. It links only the core.
add_executable(drydock-patch cli/drydock-patch.c)
target_include_directories(drydock-patch PRIVATE src)
set_target_properties(drydock-patch PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-patch PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(drydock-patch PRIVATE DRYDOCK_PATCH_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(drydock-patch PRIVATE drydockcore)
if(APPLE)
  mavericks_assert_binary_compatible(drydock-patch)
endif()

# drydock-codesign: the code signatures of Mach-O files, on any host. It links only the core.
add_executable(drydock-codesign cli/drydock-codesign.c)
target_include_directories(drydock-codesign PRIVATE src)
set_target_properties(drydock-codesign PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-codesign PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(drydock-codesign PRIVATE DRYDOCK_CODESIGN_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(drydock-codesign PRIVATE drydockcore)
if(APPLE)
  mavericks_assert_binary_compatible(drydock-codesign)
endif()

# spec: drydock-objc finds its reference set at realpath(binary)/../../share/drydock/objc/reference, and
#       drydock-resources finds that and its own at realpath(binary)/../../share/drydock/resources/reference; analyze
#       --overlay NAME is a directory of realpath(binary)/../../share/drydock/objc/overlays; drydock-electron finds its
#       tables at realpath(binary)/../../share/drydock/electron/reference.
install(TARGETS drydock-objc RUNTIME DESTINATION bin)
install(TARGETS drydock-resources RUNTIME DESTINATION bin)
install(TARGETS drydock-xcode RUNTIME DESTINATION bin)
install(TARGETS drydock-verdict RUNTIME DESTINATION bin)
install(TARGETS drydock-patch RUNTIME DESTINATION bin)
install(TARGETS drydock-codesign RUNTIME DESTINATION bin)
install(TARGETS drydock-electron RUNTIME DESTINATION bin)
install(DIRECTORY "reference/objc/" DESTINATION share/drydock/objc/reference)
install(DIRECTORY "reference/objc-overlays/" DESTINATION share/drydock/objc/overlays)
install(DIRECTORY "reference/resources/" DESTINATION share/drydock/resources/reference)
install(DIRECTORY "reference/electron/" DESTINATION share/drydock/electron/reference)

option(DRYDOCK_BUILD_UPDATER "Build the Sparkle updater the .pkg ships (fetches Sparkle at configure time)" OFF)
if(DRYDOCK_BUILD_UPDATER)
  include(MavericksSparkle)
  mavericks_add_updater_app(
    PRODUCT drydock
    PRODUCT_NAME "Drydock"
    ALLOW_GENERIC
    VERSION "${MAVERICKS_VERSION}"
    CONFIRM_TITLE "Drydock updated"
    CONFIRM_BODY "Drydock was updated. The next drydock-macho-rewrite you run is the new version.")
endif()

enable_testing()

# The clang22 prefix every test builds its fixtures with (tests/lib/toolchain.sh). Empty, with a warning, when the
# fetch fails: the product still builds, and each test that needs a fixture compiler says so and fails.
set(DRYDOCK_CLANG22 "" CACHE PATH "clang22 prefix the tests build fixtures with; empty fetches the pinned one")
if(DRYDOCK_CLANG22 STREQUAL "")
  execute_process(COMMAND sh "${MavericksShipyard_SCRIPTS}/fetch_clang22.sh" "${CMAKE_CURRENT_SOURCE_DIR}/components/objc-receipt-clang"
    OUTPUT_VARIABLE DRYDOCK_CLANG22 OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_VARIABLE DRYDOCK_CLANG22_ERR RESULT_VARIABLE DRYDOCK_CLANG22_RC)
  if(NOT DRYDOCK_CLANG22_RC EQUAL 0 OR NOT EXISTS "${DRYDOCK_CLANG22}/bin/clang")
    set(DRYDOCK_CLANG22 "")
    message(WARNING "no clang22 for the tests' fixtures (fetch_clang22.sh exited ${DRYDOCK_CLANG22_RC}: ${DRYDOCK_CLANG22_ERR}); "
      "tests that build fixtures will fail saying so. Set DRYDOCK_CLANG22 to a clang22 prefix.")
  endif()
endif()

# The suites run the tools in DRYDOCK_TOOL_DIR, an installed bin/, instead of this build's: they are handed a farm of
# symlinks to it plus this build's fixture helpers (tests/lib/tool-dir.sh). Unit tests and the oracles still run
# this build's own programs; tool_dir_test names them.
set(DRYDOCK_TOOL_DIR "" CACHE PATH "an installed Drydock bin/ the suites run instead of this build's tools")
set(DRYDOCK_TOOL_HELPERS makefat fatcheck mklinkedit raise_corpus mkkext)
if(DRYDOCK_TOOL_DIR STREQUAL "")
  set(DRYDOCK_BIN "$<TARGET_FILE_DIR:drydock-macho-rewrite>")
  set(DRYDOCK_DMR "$<TARGET_FILE:drydock-macho-rewrite>")
  set(DRYDOCK_OBJC_EXE "$<TARGET_FILE:drydock-objc>")
  set(DRYDOCK_RESOURCES_EXE "$<TARGET_FILE:drydock-resources>")
  set(DRYDOCK_XCODE_EXE "$<TARGET_FILE:drydock-xcode>")
  set(DRYDOCK_VERDICT_EXE "$<TARGET_FILE:drydock-verdict>")
  set(DRYDOCK_PATCH_EXE "$<TARGET_FILE:drydock-patch>")
  set(DRYDOCK_CODESIGN_EXE "$<TARGET_FILE:drydock-codesign>")
  set(DRYDOCK_ELECTRON_EXE "$<TARGET_FILE:drydock-electron>")
else()
  set(DRYDOCK_BIN "${CMAKE_BINARY_DIR}/tool-dir")
  set(DRYDOCK_DMR "${DRYDOCK_BIN}/drydock-macho-rewrite")
  set(DRYDOCK_OBJC_EXE "${DRYDOCK_BIN}/drydock-objc")
  set(DRYDOCK_RESOURCES_EXE "${DRYDOCK_BIN}/drydock-resources")
  set(DRYDOCK_XCODE_EXE "${DRYDOCK_BIN}/drydock-xcode")
  set(DRYDOCK_VERDICT_EXE "${DRYDOCK_BIN}/drydock-verdict")
  set(DRYDOCK_PATCH_EXE "${DRYDOCK_BIN}/drydock-patch")
  set(DRYDOCK_CODESIGN_EXE "${DRYDOCK_BIN}/drydock-codesign")
  set(DRYDOCK_ELECTRON_EXE "${DRYDOCK_BIN}/drydock-electron")
  set(helpers "")
  foreach(h IN LISTS DRYDOCK_TOOL_HELPERS)
    list(APPEND helpers "$<TARGET_FILE:${h}>")
  endforeach()
  add_custom_target(tool_dir ALL
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/tool-dir.sh" "${DRYDOCK_BIN}" "${DRYDOCK_TOOL_DIR}" ${helpers}
    VERBATIM)
endif()

if(APPLE)
  set(DRYDOCK_TEST_ARCH "${CMAKE_OSX_ARCHITECTURES}")
  if(DRYDOCK_TEST_ARCH STREQUAL "" OR DRYDOCK_TEST_ARCH MATCHES ";")
    message(FATAL_ERROR "CMAKE_OSX_ARCHITECTURES must be exactly one architecture (x86_64 or arm64), not '${DRYDOCK_TEST_ARCH}'")
  endif()
endif()

# Every test goes through here: Mach-O tests are launched by the hardware gate, so a host that cannot execute
# DRYDOCK_TEST_ARCH skips (77) rather than failing with "Bad CPU type". Linux runs ELF, so no launcher there.
function(drydock_add_test)
  set(cmd "")
  set(mode "")
  set(name "")
  set(wd "")
  set(first TRUE)
  math(EXPR last "${ARGC} - 1")
  foreach(i RANGE 0 ${last})
    set(a "${ARGV${i}}")
    if(a STREQUAL "NAME" OR a STREQUAL "COMMAND" OR a STREQUAL "WORKING_DIRECTORY")
      set(mode "${a}")
      if(a STREQUAL "COMMAND")
        set(first TRUE)
      endif()
    elseif(mode STREQUAL "NAME")
      set(name "${a}")
    elseif(mode STREQUAL "WORKING_DIRECTORY")
      set(wd "${a}")
    elseif(mode STREQUAL "COMMAND")
      if(first AND TARGET "${a}")
        set(a "\$<TARGET_FILE:${a}>")
      endif()
      set(first FALSE)
      if(a STREQUAL "${DRYDOCK_BIN}")
        set_property(GLOBAL APPEND PROPERTY DRYDOCK_BIN_TESTS "${name}")
      endif()
      string(APPEND cmd " [==[${a}]==]")
    endif()
  endforeach()
  if(APPLE)
    set(cmd " [==[sh]==] [==[${CMAKE_SOURCE_DIR}/tests/lib/exec-arch.sh]==] [==[--launch]==] [==[${DRYDOCK_TEST_ARCH}]==] [==[--]==]${cmd}")
  endif()
  set(extra "")
  if(wd)
    set(extra " WORKING_DIRECTORY [==[${wd}]==]")
  endif()
  cmake_language(EVAL CODE "add_test(NAME [==[${name}]==] COMMAND${cmd}${extra})")
  set_tests_properties("${name}" PROPERTIES SKIP_RETURN_CODE 77)
endfunction()

function(drydock_macos_test name reason)
  if(APPLE)
    drydock_add_test(NAME ${name} ${ARGN})
    set_property(TEST ${name} APPEND PROPERTY LABELS macos-only)
  else()
    drydock_add_test(NAME ${name} COMMAND sh -c "echo \"SKIP $0: needs macOS: $1\"; exit 77" ${name} "${reason}")
    set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 LABELS macos-only)
  endif()
endfunction()

# CI's conventions gate, here too, so a push is not the first run of it.
drydock_add_test(NAME family_conventions
  COMMAND sh -c "python3 -c 'import yaml' || { echo 'family_conventions needs python3 with PyYAML: python3 -m pip install pyyaml' >&2; exit 1; }; exec sh \"$0\"/check-family-conventions.sh"
          "${MavericksShipyard_SCRIPTS}"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
set_property(TEST family_conventions APPEND PROPERTY LABELS not-in-guest)

# platform: host-agnostic -- the Linux archive's ISA/glibc measurement is exercised with a stub readelf.
drydock_add_test(NAME elf_needs_all COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_needs_all_test.sh)
# platform: host-agnostic -- the committed nib fixtures still match the XIBs they were compiled from.
drydock_add_test(NAME resources_fixtures_current COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/fixtures-current-test.sh)
# platform: host-agnostic -- NIBArchive nibs are read as bytes on every host.
drydock_add_test(NAME resources_nibarchive COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/nibarchive-test.sh)
set_tests_properties(resources_nibarchive PROPERTIES ENVIRONMENT "DRYDOCK_RESOURCES_GRAPH_DRIVER=$<TARGET_FILE:resources-graph-driver>")
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), catches a read past the nib's last byte.
  drydock_add_test(NAME resources_nibarchive_gmalloc COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/nibarchive-test.sh)
  set_property(TEST resources_nibarchive_gmalloc APPEND PROPERTY LABELS macos-only)
  set_tests_properties(resources_nibarchive_gmalloc PROPERTIES ENVIRONMENT
    "DRYDOCK_RESOURCES_GRAPH_DRIVER=$<TARGET_FILE:resources-graph-driver>;DRYDOCK_RESOURCES_GMALLOC=1")
endif()
# platform: host-agnostic -- reads nibs and reference tables, and links its one Mach-O fixture with the pinned clang22.
set(DRYDOCK_RESOURCES_CHAINS_ENV "DRYDOCK_RESOURCES_CHAINS_DRIVER=$<TARGET_FILE:resources-chains-driver>;DRYDOCK_RESOURCES_GRAPH_DRIVER=$<TARGET_FILE:resources-graph-driver>;SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
drydock_add_test(NAME resources_chains COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/chains-test.sh)
set_tests_properties(resources_chains PROPERTIES ENVIRONMENT "${DRYDOCK_RESOURCES_CHAINS_ENV}")
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), under hostile reference rows and swapper names.
  drydock_add_test(NAME resources_chains_gmalloc COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/chains-test.sh)
  set_property(TEST resources_chains_gmalloc APPEND PROPERTY LABELS macos-only)
  set_tests_properties(resources_chains_gmalloc PROPERTIES ENVIRONMENT "${DRYDOCK_RESOURCES_CHAINS_ENV};DRYDOCK_RESOURCES_GMALLOC=1")
endif()
# platform: host-agnostic -- dumps committed nibs and parses hand-written dumps as bytes on every host.
set(DRYDOCK_RESOURCES_REZ_ENV "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE};DRYDOCK_RESOURCES_REZ_DRIVER=$<TARGET_FILE:resources-rez-driver>")
drydock_add_test(NAME resources_rez COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/rez-test.sh)
set_tests_properties(resources_rez PROPERTIES ENVIRONMENT "${DRYDOCK_RESOURCES_REZ_ENV}")
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), under hand-written and malformed dumps.
  drydock_add_test(NAME resources_rez_gmalloc COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/rez-test.sh)
  set_property(TEST resources_rez_gmalloc APPEND PROPERTY LABELS macos-only)
  set_tests_properties(resources_rez_gmalloc PROPERTIES ENVIRONMENT "${DRYDOCK_RESOURCES_REZ_ENV};DRYDOCK_RESOURCES_GMALLOC=1")
endif()
# platform: host-agnostic -- binary plists are written, read and rewritten as bytes on every host.
drydock_add_test(NAME resources_bplist COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/bplist-test.sh)
set_tests_properties(resources_bplist PROPERTIES ENVIRONMENT "DRYDOCK_RESOURCES_BPLIST_DRIVER=$<TARGET_FILE:resources-bplist-driver>")
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), under truncated and hostile plists.
  drydock_add_test(NAME resources_bplist_gmalloc COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/bplist-test.sh)
  set_property(TEST resources_bplist_gmalloc APPEND PROPERTY LABELS macos-only)
  set_tests_properties(resources_bplist_gmalloc PROPERTIES ENVIRONMENT
    "DRYDOCK_RESOURCES_BPLIST_DRIVER=$<TARGET_FILE:resources-bplist-driver>;DRYDOCK_RESOURCES_GMALLOC=1")
endif()
# platform: macOS-only -- Apple's plutil checks and re-encodes the writer's output.
drydock_macos_test(resources_bplist_plutil "plutil judges the writer's output"
  COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/bplist-plutil-test.sh)
if(APPLE)
  set_tests_properties(resources_bplist_plutil PROPERTIES ENVIRONMENT
    "DRYDOCK_RESOURCES_BPLIST_DRIVER=$<TARGET_FILE:resources-bplist-driver>")
endif()
# platform: host-agnostic -- keyed archives built from dumps of committed nibs, and Apple's own 10.9 compiles read.
set(DRYDOCK_RESOURCES_KEYED_ENV "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE};DRYDOCK_RESOURCES_KEYED_DRIVER=$<TARGET_FILE:resources-keyed-driver>;DRYDOCK_RESOURCES_BPLIST_DRIVER=$<TARGET_FILE:resources-bplist-driver>")
drydock_add_test(NAME resources_keyed COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/keyed-test.sh)
set_tests_properties(resources_keyed PROPERTIES ENVIRONMENT "${DRYDOCK_RESOURCES_KEYED_ENV}")
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), under hostile and hand-edited archives.
  drydock_add_test(NAME resources_keyed_gmalloc COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/keyed-test.sh)
  set_property(TEST resources_keyed_gmalloc APPEND PROPERTY LABELS macos-only)
  set_tests_properties(resources_keyed_gmalloc PROPERTIES ENVIRONMENT "${DRYDOCK_RESOURCES_KEYED_ENV};DRYDOCK_RESOURCES_GMALLOC=1")
endif()
# platform: host-agnostic -- the command line, on committed nibs.
drydock_add_test(NAME resources_cli COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/cli-test.sh)
set_tests_properties(resources_cli PROPERTIES ENVIRONMENT "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE}")
drydock_add_test(NAME resources_findings COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/findings-test.sh)
set_tests_properties(resources_findings PROPERTIES ENVIRONMENT "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE}")
drydock_add_test(NAME resources_adapt COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/adapt-test.sh)
set_tests_properties(resources_adapt PROPERTIES ENVIRONMENT "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE}")
drydock_add_test(NAME resources_convert COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/convert-test.sh)
set_tests_properties(resources_convert PROPERTIES ENVIRONMENT "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE}")
drydock_add_test(NAME resources_walkup COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/walkup-test.sh)
set_tests_properties(resources_walkup PROPERTIES ENVIRONMENT
  "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
drydock_add_test(NAME resources_check COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/check-test.sh)
set_tests_properties(resources_check PROPERTIES ENVIRONMENT "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE}")
# platform: 10.9 only -- converted nibs instantiated by AppKit on the floor; elsewhere a skip, exit 77. The guest has
# clang22 and the SDK, so there it would run, not skip; it is kept out because AppKit there may have no window server
# session to instantiate in (unverified), and a failure for that reason would fail the release.
if(APPLE)
  drydock_add_test(NAME resources_instantiate COMMAND sh -c "if [ \"$(uname -r | cut -d. -f1)\" = 13 ]; then exec sh \"$0\"; fi; echo \"SKIP $1: AppKit on 10.9\"; exit 77"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/instantiate-test.sh" resources_instantiate)
  set_property(TEST resources_instantiate APPEND PROPERTY LABELS macos-only)
  set_tests_properties(resources_instantiate PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
    "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
else()
  drydock_macos_test(resources_instantiate "AppKit on 10.9")
endif()
set_property(TEST resources_instantiate APPEND PROPERTY LABELS not-in-guest)
# platform: a maintainer test -- macFUSE's compiled pane nib is never committed; DRYDOCK_RESOURCES_MACFUSE_NIB names it,
# from this cache entry or else the environment ctest runs in. Unset, the test skips (77). Kept out of the guest.
set(DRYDOCK_RESOURCES_MACFUSE_NIB "" CACHE FILEPATH "macFUSE's NIBArchive preference pane nib, for resources_macfuse_pane")
if(APPLE)
  set(drydock_macfuse_env "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
  if(NOT DRYDOCK_RESOURCES_MACFUSE_NIB STREQUAL "")
    string(APPEND drydock_macfuse_env ";DRYDOCK_RESOURCES_MACFUSE_NIB=${DRYDOCK_RESOURCES_MACFUSE_NIB}")
  endif()
  drydock_add_test(NAME resources_macfuse_pane COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/macfuse-pane-test.sh)
  set_property(TEST resources_macfuse_pane APPEND PROPERTY LABELS macos-only)
  set_tests_properties(resources_macfuse_pane PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "${drydock_macfuse_env}")
else()
  drydock_macos_test(resources_macfuse_pane "a maintainer test: macFUSE's pane nib on a maintainer's Mac")
endif()
set_property(TEST resources_macfuse_pane APPEND PROPERTY LABELS not-in-guest)
if(NOT APPLE)
  # platform: non-Apple only -- the built ELF executables against the Linux archive's glibc floor. Not registered
  # on macOS, so the 10.9 guest's did-not-run allowlist never meets it; on an old-glibc host it SKIPs (77).
  drydock_add_test(NAME linux_glibc_floor_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/linux_glibc_floor_test.sh
    "${DRYDOCK_CODESIGN_EXE}" "${DRYDOCK_DMR}" "${DRYDOCK_OBJC_EXE}" "${DRYDOCK_RESOURCES_EXE}" "${DRYDOCK_VERDICT_EXE}" "${DRYDOCK_PATCH_EXE}" "${DRYDOCK_XCODE_EXE}"
    "${DRYDOCK_ELECTRON_EXE}")
endif()

# The hardware gate every test is launched through.
# platform: host-agnostic -- forced through DRYDOCK_HOST_ARM64.
drydock_add_test(NAME semicolon_args_test
  COMMAND sh -c "a=1; [ \"\$#\" = 2 ] && [ \"\$1\" = 'x;y' ] && exit 0; exit 1" sh "x;y" z)
drydock_add_test(NAME exec_arch_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/exec_arch_test.sh)
drydock_add_test(NAME exec_arch_sweep_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/exec_arch_sweep_test.sh)
set_property(TEST exec_arch_sweep_test APPEND PROPERTY LABELS not-in-guest)
drydock_add_test(NAME rosetta_free_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/rosetta_free_test.sh)
set_property(TEST rosetta_free_test APPEND PROPERTY LABELS not-in-guest)
drydock_macos_test(exec_gate_rows_test "gated rows skip on an arm64-only host and fail in strict mode"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/exec_gate_rows_test.sh" "${DRYDOCK_BIN}")
drydock_macos_test(check_runs_gate_test "a configure-time run happens only where can_exec allows"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_runs_gate_test.sh" "${CMAKE_COMMAND}" "${CMAKE_C_COMPILER}"
          "${CMAKE_OSX_SYSROOT}" "${DRYDOCK_TEST_ARCH}")

# No test builds or inspects a fixture with the host's compiler or binutils.
# platform: host-agnostic -- scans the tests' own sources.
drydock_add_test(NAME fixture_toolchain_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixture_toolchain_test.sh)

# The imported Objective-C analyzer is byte-identical to shipyard's.
drydock_add_test(NAME objc_import_identity COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/import_identity_test.sh)

# platform: host-agnostic -- drydock-objc receipt, on every host. It fetches the pinned clang22 and floor SDK.
# DRYDOCK_OBJC_ARCH is drydock-objc's own architecture, so a test that has it dlopen a libclang fetches one that
# carries that architecture, not the shell's.
drydock_add_test(NAME objc_source_inventory_host COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-source-inventory-host-test.sh)
set_tests_properties(objc_source_inventory_host PROPERTIES TIMEOUT 3600 ENVIRONMENT
  "DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE};DRYDOCK_OBJC_ARCH=${CMAKE_OSX_ARCHITECTURES};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")

drydock_add_test(NAME objc_jansson COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/jansson-test.sh)
set_tests_properties(objc_jansson PROPERTIES ENVIRONMENT "DRYDOCK_OBJC_JANSSON_DRIVER=$<TARGET_FILE:objc-jansson-driver>")
drydock_add_test(NAME objc_json COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-json-test.sh)
set_tests_properties(objc_json PROPERTIES ENVIRONMENT "DRYDOCK_OBJC_JSON_DRIVER=$<TARGET_FILE:objc-json-driver>")
# platform: host-agnostic -- drydock-objc's front end is C on every host; its inputs are JSON written by the test.
drydock_add_test(NAME objc_strict_input COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-strict-input-test.sh)
set_tests_properties(objc_strict_input PROPERTIES ENVIRONMENT "DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE}")

# The analyzer's tests, moved from shipyard (tests/objc/objc-*-test.sh), plus
# drydock-objc's own defaults (cli-test.sh). They reach the analyzer as
# DRYDOCK_OBJC, the reader harness as DRYDOCK_OBJC_READER_DRIVER, the arity
# harness as DRYDOCK_OBJC_ARITY_DRIVER, the v0 demangler's as
# DRYDOCK_OBJC_DEMANGLE_DRIVER, the registration executor's as
# DRYDOCK_OBJC_REGEXEC_DRIVER, this repo's Mach-O query tool as
# DRYDOCK_MACHO_REWRITE (its imports TSV: modern Xcode has no dyldinfo), and
# shipyard's fetchers through SHIPYARD_SCRIPTS -- the directory build/msc.sh
# resolves, which is find_package(MavericksShipyard)'s scripts. They fetch the
# pinned SDKs and clang22, and the reference-set test regenerates the set, so
# they take minutes.
foreach(t arity attest binding classification closure compare dependency-map evidence-schema2 inline inline-map source-hash guard-evidence resolve refresh provider reader regexec report report-parity gh-acceptance line-order sdk-inventory sdk-signatures tail overlay-facts overlay overlay-pin overlay-cleanup aqua-webkit cli)
  string(REPLACE "-" "_" n "${t}")
  if(t STREQUAL "cli")
    set(f cli-test.sh)
  else()
    set(f objc-${t}-test.sh)
  endif()
  drydock_add_test(NAME objc_${n} COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/${f}")
  set_tests_properties(objc_${n} PROPERTIES TIMEOUT 3600 ENVIRONMENT
    "DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE};DRYDOCK_OBJC_ARCH=${CMAKE_OSX_ARCHITECTURES};DRYDOCK_OBJC_ANALYZER_ID=${DRYDOCK_OBJC_ANALYZER_ID};DRYDOCK_OBJC_READER_DRIVER=$<TARGET_FILE:objc-reader-driver>;DRYDOCK_OBJC_ARITY_DRIVER=$<TARGET_FILE:objc-arity-driver>;DRYDOCK_OBJC_DEMANGLE_DRIVER=$<TARGET_FILE:objc-demangle-driver>;DRYDOCK_OBJC_REGEXEC_DRIVER=$<TARGET_FILE:objc-regexec-driver>;DRYDOCK_OBJC_LINES_DRIVER=$<TARGET_FILE:objc-lines-driver>;DRYDOCK_OBJC_INLINE_DRIVER=$<TARGET_FILE:objc-inline-driver>;DRYDOCK_OBJC_OVERLAY_DRIVER=$<TARGET_FILE:objc-overlay-driver>;DRYDOCK_MACHO_REWRITE=${DRYDOCK_DMR};DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>;SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS};DRYDOCK_BUILD_DIR=${CMAKE_BINARY_DIR};DRYDOCK_CTEST=${CMAKE_CTEST_COMMAND}")
endforeach()
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), over every damaged overlay objc_overlay refuses.
  drydock_add_test(NAME objc_overlay_gmalloc_macos COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-overlay-test.sh")
  set_property(TEST objc_overlay_gmalloc_macos APPEND PROPERTY LABELS macos-only)
  set_tests_properties(objc_overlay_gmalloc_macos PROPERTIES TIMEOUT 3600 ENVIRONMENT
    "DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS};DRYDOCK_OBJC_GMALLOC=1")
endif()
# platform: the halves of these two that compile and run the Mach-O libclang semantic reader (objc-sdk-inventory.sh builds
# it with the pinned clang22 and runs it) have no Linux form; the argument checks that need no compiler stay above.
foreach(t sdk-inventory sdk-signatures)
  string(REPLACE "-" "_" n "${t}")
  drydock_macos_test(objc_${n}_macos "the wrapper builds and runs a Mach-O libclang reader"
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-${t}-macos-test.sh")
  set_tests_properties(objc_${n}_macos PROPERTIES TIMEOUT 3600 ENVIRONMENT
    "DRYDOCK_OBJC_ARCH=${CMAKE_OSX_ARCHITECTURES};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
endforeach()
drydock_macos_test(objc_overlay_generate_macos "it makes and mounts a disk image, and runs a Mach-O libclang reader"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-overlay-generate-macos-test.sh")
set_tests_properties(objc_overlay_generate_macos PROPERTIES TIMEOUT 3600 ENVIRONMENT
  "DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE};DRYDOCK_OBJC_ARCH=${CMAKE_OSX_ARCHITECTURES};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
# platform: its input is codex's kept repro under one maintainer's ~/Library/Caches, so it runs on that Mac alone and
# skips (77) wherever the repro is absent; on Linux it is macos-only.
if(APPLE)
  drydock_add_test(NAME objc_attest_codex COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-attest-codex-test.sh")
  set_property(TEST objc_attest_codex APPEND PROPERTY LABELS macos-only)
  set_tests_properties(objc_attest_codex PROPERTIES TIMEOUT 3600 ENVIRONMENT
    "DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE};DRYDOCK_OBJC_ARCH=${CMAKE_OSX_ARCHITECTURES};DRYDOCK_OBJC_ANALYZER_ID=${DRYDOCK_OBJC_ANALYZER_ID};DRYDOCK_MACHO_REWRITE=${DRYDOCK_DMR};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
else()
  drydock_macos_test(objc_attest_codex "a maintainer test: it measures codex's kept repro under one Mac's ~/Library/Caches")
endif()
# platform: the reference-set test DYLD-inserts fixture dylibs into a system process, which CI's macOS 26 runner
# refuses (an arm64 dylib into an arm64e process); in shipyard it was a maintainer test, run by hand on the 10.9
# box and the modern Mac. It runs on Darwin 13 (10.9), or anywhere DRYDOCK_OBJC_MAINTAINER=1 asks; elsewhere it
# is a skip, exit 77. The rebuild test, which regenerates reference/objc from its recipe over the pinned SDKs,
# and the iTerm2 acceptance test, which measures upstream iTerm2 3.0.15 from the cached zip, are gated alike:
# each takes minutes, a maintainer's check. On Linux they are macos-only.
foreach(t reference-set reference-rebuild iterm2-acceptance)
  string(REPLACE "-" "_" n "${t}")
  set(f objc-${t}-test.sh)
  if(APPLE)
    # Registered by hand, not through drydock_macos_test: its ARGN would split the script at each semicolon.
    drydock_add_test(NAME objc_${n} COMMAND sh -c "if [ \"$(uname -r | cut -d. -f1)\" = 13 ] || [ \"\${DRYDOCK_OBJC_MAINTAINER:-}\" = 1 ]; then exec sh \"$0\"; fi; echo \"SKIP $1: a maintainer test -- it runs on 10.9, or here with DRYDOCK_OBJC_MAINTAINER=1\"; exit 77"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/${f}" objc_${n})
    set_property(TEST objc_${n} APPEND PROPERTY LABELS macos-only)
    # reference-set and reference-rebuild are serial, ~25 and ~47 minutes on a quiet 10.9 host, and twice that
    # beside a VM and other builds; an hour's limit timed both out (2026-12-07).
    if(t STREQUAL "iterm2-acceptance")
      set(limit 3600)
    else()
      set(limit 7200)
    endif()
    set_tests_properties(objc_${n} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT ${limit} ENVIRONMENT
      "DRYDOCK_REFERENCE_STAMPS=${CMAKE_BINARY_DIR}/reference-stamps;DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE};DRYDOCK_OBJC_ARCH=${CMAKE_OSX_ARCHITECTURES};DRYDOCK_OBJC_ANALYZER_ID=${DRYDOCK_OBJC_ANALYZER_ID};DRYDOCK_MACHO_REWRITE=${DRYDOCK_DMR};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
  else()
    if(t STREQUAL "reference-rebuild")
      drydock_macos_test(objc_${n} "a maintainer test: it rebuilds the committed map from its recipe, which needs the floor host's pinned SDKs and clang")
    elseif(t STREQUAL "reference-set")
      drydock_macos_test(objc_${n} "a maintainer test: it DYLD-inserts into a system process")
    else()
      drydock_macos_test(objc_${n} "a maintainer test: it measures a cached upstream app")
    endif()
  endif()
  set_property(TEST objc_${n} APPEND PROPERTY LABELS not-in-guest)
endforeach()
# platform: that repro is on one maintainer's Mac alone; elsewhere the test skips, which the guest's suite would refuse.
set_property(TEST objc_attest_codex APPEND PROPERTY LABELS not-in-guest)
# platform: the codex #52 artifact is on a maintainer's host, named by DRYDOCK_CODEX_ARTIFACT; elsewhere the test skips
# (77), which the guest's suite would refuse; on Linux it is macos-only.
drydock_macos_test(objc_tail_codex "a maintainer test: it measures the codex #52 artifact DRYDOCK_CODEX_ARTIFACT names"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-tail-codex-test.sh")
set_tests_properties(objc_tail_codex PROPERTIES TIMEOUT 7200 ENVIRONMENT
  "DRYDOCK_OBJC=${DRYDOCK_OBJC_EXE};SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
set_property(TEST objc_tail_codex APPEND PROPERTY LABELS not-in-guest)

# Hermetic: the grow, every base-relative re-baser, mg_verify and mg_plausible,
# against synthetic images built in memory. -Wno-unused-function because
# src/grow.h declares helpers this translation unit does not all call.
add_executable(grow_test tests/grow_test.c)
# -Wall: a -Wfortify-source "will always overflow" strcpy into a char[16]
# segname/sectname fires here at compile time, on any host, before a
# modern-clang runner would abort at run time building the same fixture
# (tests/README.md, lesson nine).
target_compile_options(grow_test PRIVATE -O2 -Wall -Wno-unused-function)
target_link_libraries(grow_test PRIVATE drydockcore)
drydock_add_test(NAME grow_test COMMAND grow_test)

# Hermetic: a load command shorter than its struct, last in an image that ends
# at a PROT_NONE page, so a grow that reads past it faults on any host, CI's
# included, where grow_test's cut images fault only under libgmalloc.
add_executable(guard_page_test tests/guard_page_test.c)
target_compile_options(guard_page_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(guard_page_test PRIVATE drydockcore)
drydock_add_test(NAME guard_page_test COMMAND guard_page_test)
set_tests_properties(guard_page_test PROPERTIES SKIP_RETURN_CODE 77)

# Reads tests/fixture.macho, a real 10.9-built executable, so the walk is
# exercised against a binary a linker actually emitted rather than one this test
# invented. WORKING_DIRECTORY is the source dir because the fixture path is
# relative. (change_dylib_test.sh, below, needs no WORKING_DIRECTORY of its
# own: it `cd`s to its own directory itself, the way every sh-based test here
# does.)
add_executable(image_test tests/image_test.c)
target_compile_options(image_test PRIVATE -O2 -Wall)
target_link_libraries(image_test PRIVATE drydockcore)
drydock_add_test(NAME image_test COMMAND image_test
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

# Hermetic tests for src/trie.c's export-trie rebuild: decode,
# shift, re-serialize, all against hand-built and hand-computed trie byte
# buffers -- no fixture file needed, same reasoning as grow_test.
add_executable(trie_test tests/trie_test.c)
target_compile_options(trie_test PRIVATE -O2 -Wall)
target_link_libraries(trie_test PRIVATE drydockcore)
drydock_add_test(NAME trie_test COMMAND trie_test)

# puff (vendor/puff) and src/gz.c: a committed gzip fixture decodes to its text, and a member that
# disagrees with its trailer is rejected.
add_executable(inflate_test tests/inflate_test.c)
target_compile_options(inflate_test PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(inflate_test PRIVATE drydockcore)
drydock_add_test(NAME inflate_test COMMAND inflate_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/inflate/hello.gz")

# src/walk*.c over trees built in a scratch directory and the committed zips, jars and ASARs of tests/fixtures/walk
# (written by its make.sh): addresses, kinds, order, links, digests, limits.
add_executable(walk_test tests/walk_test.c)
target_compile_options(walk_test PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(walk_test PRIVATE drydockcore)
drydock_add_test(NAME walk_test COMMAND walk_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixture.macho"
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/walk")
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), catches a read past a member's last byte.
  drydock_add_test(NAME walk_test_gmalloc COMMAND sh -c "[ -f /usr/lib/libgmalloc.dylib ] || { echo 'SKIP: no /usr/lib/libgmalloc.dylib'; exit 77; }; DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib MALLOC_STRICT_SIZE=1 exec \"$0\" \"$1\" \"$2\""
    "$<TARGET_FILE:walk_test>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixture.macho" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/walk")
  set_property(TEST walk_test_gmalloc APPEND PROPERTY LABELS macos-only)
endif()

# platform: host-agnostic -- drydock-verdict --walk's TSV for committed fixtures and trees built from them,
# byte for byte against tests/fixtures/walk/*.expected; its exits and --limits.
drydock_add_test(NAME verdict_walk COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_walk_test.sh)
set_tests_properties(verdict_walk PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE}")
add_executable(electron_content_test tests/electron_content_test.c src/electron/configuration.c src/electron/options.c
  src/electron/classes.c src/electron/defaults.c src/electron/match.c)
target_include_directories(electron_content_test PRIVATE src)
set_target_properties(electron_content_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_content_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_content_test PRIVATE _XOPEN_SOURCE=700)
endif()
target_link_libraries(electron_content_test PRIVATE drydock_electron_core drydock_jansson drydockcore)
drydock_add_test(NAME electron_content_test COMMAND electron_content_test "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron"
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/electron-hfs-names.tsv")
add_executable(electron_framework_test tests/electron_framework_test.c)
target_include_directories(electron_framework_test PRIVATE src)
set_target_properties(electron_framework_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_framework_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_framework_test PRIVATE _DEFAULT_SOURCE)
endif()
target_link_libraries(electron_framework_test PRIVATE drydock_electron_core drydock_jansson drydockcore)
drydock_add_test(NAME electron_framework_test COMMAND electron_framework_test
  "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
# platform: host-agnostic -- the same reader on two real apps' frameworks, fetched by digest.
drydock_add_test(NAME electron_real_framework_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_real_framework_test.sh")
set_tests_properties(electron_real_framework_test PROPERTIES ENVIRONMENT
  "DRYDOCK_ELECTRON_FRAMEWORK_TEST=$<TARGET_FILE:electron_framework_test>")
drydock_add_test(NAME electron_real_framework_skip_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_real_framework_skip_test.sh")
# platform: host-agnostic -- apps written by Python 2.7 or 3; nothing in them runs.
drydock_add_test(NAME electron_analyze_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_analyze_test.sh")
set_tests_properties(electron_analyze_test PROPERTIES TIMEOUT 1800 ENVIRONMENT "DRYDOCK_ELECTRON=${DRYDOCK_ELECTRON_EXE}")
add_executable(electron_javascript_test tests/electron_javascript_test.c src/electron/javascript.c)
target_include_directories(electron_javascript_test PRIVATE src)
set_target_properties(electron_javascript_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_javascript_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_javascript_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_javascript_test COMMAND electron_javascript_test)
add_executable(electron_javascript_read_test tests/electron_javascript_read_test.c src/electron/javascript_read.c)
target_include_directories(electron_javascript_read_test PRIVATE src)
target_compile_definitions(electron_javascript_read_test PRIVATE EJ_READ_TEST_HOOK)
set_target_properties(electron_javascript_read_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_javascript_read_test PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(electron_javascript_read_test PRIVATE drydockcore)
if(NOT APPLE)
  target_compile_definitions(electron_javascript_read_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_javascript_read_test COMMAND electron_javascript_read_test)
add_library(electron_cwd_test_app OBJECT ${DRYDOCK_ELECTRON_USES} src/electron/tree.c src/electron/payload.c src/electron/javascript.c
  src/electron/javascript_read.c src/electron/analyze.c src/electron/report.c)
target_include_directories(electron_cwd_test_app PRIVATE src)
set_target_properties(electron_cwd_test_app PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_cwd_test_app PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(electron_cwd_test_app PRIVATE EJ_READ_TEST_HOOK)
target_link_libraries(electron_cwd_test_app PRIVATE drydock_jansson)
if(NOT APPLE)
  target_compile_definitions(electron_cwd_test_app PRIVATE _XOPEN_SOURCE=700)
endif()
add_executable(electron_cwd_test_cli cli/drydock-electron.c)
target_include_directories(electron_cwd_test_cli PRIVATE src)
set_target_properties(electron_cwd_test_cli PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_cwd_test_cli PRIVATE -O2 -Wall -Wextra -Werror)
target_compile_definitions(electron_cwd_test_cli PRIVATE DRYDOCK_ELECTRON_VERSION="${MAVERICKS_VERSION}")
target_link_libraries(electron_cwd_test_cli PRIVATE electron_cwd_test_app drydock_electron_core ${DRYDOCK_VERDICT_LIBS})
drydock_add_test(NAME electron_cwd_failure_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_cwd_failure_test.sh")
set_tests_properties(electron_cwd_failure_test PROPERTIES ENVIRONMENT
  "DRYDOCK_ELECTRON_CWD_TEST=$<TARGET_FILE:electron_cwd_test_cli>")
add_executable(electron_graph_test tests/electron_graph_test.c src/electron/graph.c)
target_include_directories(electron_graph_test PRIVATE src)
target_compile_definitions(electron_graph_test PRIVATE EG_TEST_HOOK)
set_target_properties(electron_graph_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_graph_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_graph_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_graph_test COMMAND electron_graph_test)
add_executable(electron_page_test tests/electron_page_test.c src/electron/page.c src/electron/graph.c)
target_include_directories(electron_page_test PRIVATE src)
set_target_properties(electron_page_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_page_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_page_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_page_test COMMAND electron_page_test)
add_executable(electron_js_adapter_test tests/electron_js_adapter_test.c src/electron/js_adapter.c src/electron/graph.c)
target_include_directories(electron_js_adapter_test PRIVATE src)
target_compile_definitions(electron_js_adapter_test PRIVATE EG_TEST_HOOK)
target_link_libraries(electron_js_adapter_test PRIVATE drydock_jansson)
set_target_properties(electron_js_adapter_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_js_adapter_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_js_adapter_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_js_adapter_test COMMAND electron_js_adapter_test)
add_executable(electron_pipeline_test tests/electron_pipeline_test.c src/electron/pipeline.c
  src/electron/page.c src/electron/js_adapter.c src/electron/resolver.c
  src/electron/graph.c src/electron/javascript_read.c)
target_include_directories(electron_pipeline_test PRIVATE src)
target_link_libraries(electron_pipeline_test PRIVATE drydock_jansson drydockcore)
set_target_properties(electron_pipeline_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_pipeline_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_pipeline_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_pipeline_test COMMAND electron_pipeline_test)
add_executable(electron_resolver_test tests/electron_resolver_test.c src/electron/resolver.c
  src/electron/pipeline.c src/electron/page.c src/electron/js_adapter.c
  src/electron/graph.c src/electron/javascript_read.c)
target_include_directories(electron_resolver_test PRIVATE src)
target_link_libraries(electron_resolver_test PRIVATE drydock_jansson drydockcore)
set_target_properties(electron_resolver_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_resolver_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_resolver_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_resolver_test COMMAND electron_resolver_test)
add_executable(electron_e2e_test tests/electron_e2e_test.c src/electron/resolver.c
  src/electron/pipeline.c src/electron/page.c src/electron/js_adapter.c
  src/electron/graph.c src/electron/javascript_read.c)
target_include_directories(electron_e2e_test PRIVATE src)
target_link_libraries(electron_e2e_test PRIVATE drydock_jansson drydockcore)
set_target_properties(electron_e2e_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_e2e_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_e2e_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_e2e_test COMMAND electron_e2e_test)
add_executable(electron_report_test tests/electron_report_test.c src/electron/graph_report.c
  src/electron/graph.c)
target_include_directories(electron_report_test PRIVATE src)
target_link_libraries(electron_report_test PRIVATE drydock_jansson)
set_target_properties(electron_report_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_report_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_report_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_report_test COMMAND electron_report_test)
add_executable(electron_classes_test tests/electron_classes_test.c src/electron/classes.c)
target_include_directories(electron_classes_test PRIVATE src)
target_link_libraries(electron_classes_test PRIVATE drydock_electron_core drydock_jansson drydockcore)
set_target_properties(electron_classes_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_classes_test PRIVATE -O2 -Wall -Wextra -Werror)
drydock_add_test(NAME electron_classes_test COMMAND electron_classes_test
  "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
add_executable(electron_defaults_test tests/electron_defaults_test.c src/electron/defaults.c)
target_include_directories(electron_defaults_test PRIVATE src)
target_link_libraries(electron_defaults_test PRIVATE drydock_electron_core drydock_jansson drydockcore)
set_target_properties(electron_defaults_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_defaults_test PRIVATE -O2 -Wall -Wextra -Werror)
drydock_add_test(NAME electron_defaults_test COMMAND electron_defaults_test
  "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
add_executable(electron_match_test tests/electron_match_test.c src/electron/classes.c src/electron/match.c)
target_include_directories(electron_match_test PRIVATE src)
target_link_libraries(electron_match_test PRIVATE drydock_electron_core drydock_jansson drydockcore)
set_target_properties(electron_match_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_match_test PRIVATE -O2 -Wall -Wextra -Werror)
drydock_add_test(NAME electron_match_test COMMAND electron_match_test
  "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
add_executable(electron_app_records_test tests/electron_app_records_test.c src/electron/app_records.c)
target_include_directories(electron_app_records_test PRIVATE src)
target_link_libraries(electron_app_records_test PRIVATE drydock_electron_core drydock_jansson drydockcore)
set_target_properties(electron_app_records_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_app_records_test PRIVATE -O2 -Wall -Wextra -Werror)
drydock_add_test(NAME electron_app_records_test COMMAND electron_app_records_test
  "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
add_executable(electron_options_test tests/electron_options_test.c src/electron/options.c)
target_include_directories(electron_options_test PRIVATE src)
set_target_properties(electron_options_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_options_test PRIVATE -O2 -Wall -Wextra -Werror)
drydock_add_test(NAME electron_options_test COMMAND electron_options_test)
add_executable(electron_findings_test tests/electron_findings_test.c src/electron/findings.c)
target_include_directories(electron_findings_test PRIVATE src)
target_link_libraries(electron_findings_test PRIVATE drydock_electron_core drydock_jansson drydockcore)
set_target_properties(electron_findings_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_findings_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_findings_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_findings_test COMMAND electron_findings_test
  "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
add_executable(electron_graph_report_ea_test tests/electron_graph_report_ea_test.c
  src/electron/graph_report.c)
target_include_directories(electron_graph_report_ea_test PRIVATE src)
target_link_libraries(electron_graph_report_ea_test PRIVATE ${DRYDOCK_ELECTRON_LIBS})
set_target_properties(electron_graph_report_ea_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_graph_report_ea_test PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(electron_graph_report_ea_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_graph_report_ea_test COMMAND electron_graph_report_ea_test
  "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
add_executable(drydock-lexbor-gate tools/lexbor-gate/lexbor_gate.c)
target_include_directories(drydock-lexbor-gate SYSTEM PRIVATE vendor/lexbor)
set_target_properties(drydock-lexbor-gate PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-lexbor-gate PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(drydock-lexbor-gate PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME electron_lexbor_gate_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_lexbor_gate_test.sh")
set_tests_properties(electron_lexbor_gate_test PROPERTIES ENVIRONMENT
  "DRYDOCK_LEXBOR_GATE=$<TARGET_FILE:drydock-lexbor-gate>")
add_executable(drydock-electron-graph cli/drydock-electron-graph.c
  src/electron/graph_report.c src/electron/pipeline.c src/electron/page.c
  src/electron/resolver.c)
target_include_directories(drydock-electron-graph PRIVATE src)
target_link_libraries(drydock-electron-graph PRIVATE ${DRYDOCK_ELECTRON_LIBS})
set_target_properties(drydock-electron-graph PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(drydock-electron-graph PRIVATE -O2 -Wall -Wextra -Werror)
if(NOT APPLE)
  target_compile_definitions(drydock-electron-graph PRIVATE _XOPEN_SOURCE=700)
endif()
set(DRYDOCK_OXC_GATE "" CACHE FILEPATH "Optional path to built drydock-oxc-gate for electron_vendored_e2e_test")
foreach(part uses_json uses_runner)
  add_executable(electron_${part}_test tests/electron_${part}_test.c src/electron/${part}.c)
  target_include_directories(electron_${part}_test PRIVATE src)
  target_link_libraries(electron_${part}_test PRIVATE drydock_jansson)
  set_target_properties(electron_${part}_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
  target_compile_options(electron_${part}_test PRIVATE -O2 -Wall -Wextra -Werror)
  if(NOT APPLE)
    target_compile_definitions(electron_${part}_test PRIVATE _XOPEN_SOURCE=700)
  endif()
  drydock_add_test(NAME electron_${part}_test COMMAND electron_${part}_test)
endforeach()
if(DRYDOCK_OXC_GATE)
  get_filename_component(DRYDOCK_OXC_GATE_ABS "${DRYDOCK_OXC_GATE}" ABSOLUTE)
  drydock_add_test(NAME electron_uses_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
    sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_uses_test.sh")
  set_tests_properties(electron_uses_test PROPERTIES ENVIRONMENT
    "DRYDOCK_ELECTRON=$<TARGET_FILE:drydock-electron>;DRYDOCK_OXC_GATE=${DRYDOCK_OXC_GATE_ABS}")
  drydock_add_test(NAME electron_vendored_e2e_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
    sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_vendored_e2e_test.sh")
  set_tests_properties(electron_vendored_e2e_test PROPERTIES ENVIRONMENT
    "DRYDOCK_LEXBOR_GATE=$<TARGET_FILE:drydock-lexbor-gate>;DRYDOCK_OXC_GATE=${DRYDOCK_OXC_GATE_ABS};DRYDOCK_E2E_TEST=$<TARGET_FILE:electron_e2e_test>")
  drydock_add_test(NAME electron_graph_cli_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
    sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_graph_cli_test.sh")
  set_tests_properties(electron_graph_cli_test PROPERTIES ENVIRONMENT
    "DRYDOCK_ELECTRON_GRAPH=$<TARGET_FILE:drydock-electron-graph>;DRYDOCK_ELECTRON_CONTENT=${CMAKE_CURRENT_SOURCE_DIR}/reference/electron;DRYDOCK_LEXBOR_GATE=$<TARGET_FILE:drydock-lexbor-gate>;DRYDOCK_OXC_GATE=${DRYDOCK_OXC_GATE_ABS}")
endif()
drydock_add_test(NAME electron_replace_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_replace_test.sh")
set_tests_properties(electron_replace_test PROPERTIES TIMEOUT 300 ENVIRONMENT "DRYDOCK_ELECTRON=${DRYDOCK_ELECTRON_EXE}")
drydock_add_test(NAME electron_real_app_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_real_app_test.sh")
set_tests_properties(electron_real_app_test PROPERTIES TIMEOUT 600 ENVIRONMENT "DRYDOCK_ELECTRON=${DRYDOCK_ELECTRON_EXE}")
add_executable(electron_addon_driver tests/electron_addon_driver.c)
set_target_properties(electron_addon_driver PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(electron_addon_driver PRIVATE -O2 -Wall -Wextra -Werror)
target_include_directories(electron_addon_driver PRIVATE src)
target_link_libraries(electron_addon_driver PRIVATE drydock_electron_core drydock_jansson drydockcore)
drydock_add_test(NAME electron_addon_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_addon_test.sh")
set_tests_properties(electron_addon_test PROPERTIES TIMEOUT 600 ENVIRONMENT
  "DRYDOCK_ELECTRON_ADDON_DRIVER=$<TARGET_FILE:electron_addon_driver>")
drydock_add_test(NAME electron_native_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_native_test.sh")
set_tests_properties(electron_native_test PROPERTIES TIMEOUT 600 ENVIRONMENT
  "DRYDOCK_ELECTRON=${DRYDOCK_ELECTRON_EXE}")
# platform: host-agnostic -- the committed content against its pins; then the script that writes it, which needs git.
drydock_add_test(NAME electron_content_pin_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_content_pin_test.sh" committed)
drydock_add_test(NAME electron_content_update_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_content_pin_test.sh" update)
set_property(TEST electron_content_update_test APPEND PROPERTY LABELS not-in-guest)
set_tests_properties(electron_content_update_test PROPERTIES SKIP_RETURN_CODE 77)
# RFC 8785 canonical JSON, as the verdict's report is written.
add_executable(verdict_jcs_test tests/verdict_jcs_test.c)
set_target_properties(verdict_jcs_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(verdict_jcs_test PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(verdict_jcs_test PRIVATE drydock_verdict_core drydockcore)
drydock_add_test(NAME verdict_jcs COMMAND verdict_jcs_test)
# platform: host-agnostic -- the verdict's report and summary, its CLI, and what it stages, through a test-only driver.
add_executable(verdict-inventory-driver tests/verdict-inventory-driver.c)
set_target_properties(verdict-inventory-driver PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(verdict-inventory-driver PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(verdict-inventory-driver PRIVATE drydock_verdict_core drydockcore)
drydock_add_test(NAME verdict_core COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_core_test.sh "${DRYDOCK_BIN}"
  "$<TARGET_FILE:verdict-inventory-driver>")
set_tests_properties(verdict_core PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE}")
# The verdict's forked child, and how one drydock-objc run's exit and report become findings.
add_executable(verdict_child_test tests/verdict_child_test.c)
set_target_properties(verdict_child_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(verdict_child_test PRIVATE -O2 -Wall -Wextra -Werror)
target_include_directories(verdict_child_test PRIVATE src)
target_link_libraries(verdict_child_test PRIVATE ${DRYDOCK_VERDICT_LIBS})
drydock_add_test(NAME verdict_child COMMAND verdict_child_test)
# vd_run: in-process checks, only_electron, electron_left_out, tool name in messages, and the also visitor.
add_executable(verdict_run_test tests/verdict_run_test.c)
set_target_properties(verdict_run_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(verdict_run_test PRIVATE -O2 -Wall -Wextra -Werror)
target_include_directories(verdict_run_test PRIVATE src)
target_link_libraries(verdict_run_test PRIVATE ${DRYDOCK_VERDICT_LIBS})
drydock_add_test(NAME verdict_run
  COMMAND sh -c "ROOT=\"\$0\"; . \"\$ROOT/tests/lib/toolchain.sh\" && exec \"\$1\" \"\$ROOT\""
          "${CMAKE_CURRENT_SOURCE_DIR}" "$<TARGET_FILE:verdict_run_test>")
set_tests_properties(verdict_run PROPERTIES ENVIRONMENT "SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
# platform: host-agnostic -- check 8, drydock-objc's strict analysis at --depth full, on objc fixtures built here.
drydock_add_test(NAME verdict_objc COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_objc_test.sh)
set_tests_properties(verdict_objc PROPERTIES ENVIRONMENT
  "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE};DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>;SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
# The CodeDirectory shapes the code-signature check recognises, and its reading of a signature.
add_executable(verdict_codesig_test tests/verdict_codesig_test.c)
set_target_properties(verdict_codesig_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(verdict_codesig_test PRIVATE -O2 -Wall -Wextra -Werror)
target_include_directories(verdict_codesig_test PRIVATE src)
target_link_libraries(verdict_codesig_test PRIVATE drydock_verdict_core drydockcore)
drydock_add_test(NAME verdict_codesig COMMAND verdict_codesig_test)
# The XML property list reader Info.plist is read with, and the malformed inputs it refuses.
add_executable(verdict_xmlplist_test tests/verdict_xmlplist_test.c)
set_target_properties(verdict_xmlplist_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(verdict_xmlplist_test PRIVATE -O2 -Wall -Wextra -Werror)
target_include_directories(verdict_xmlplist_test PRIVATE src)
target_link_libraries(verdict_xmlplist_test PRIVATE ${DRYDOCK_VERDICT_LIBS})
drydock_add_test(NAME verdict_xmlplist COMMAND verdict_xmlplist_test)
# platform: host-agnostic -- checks 2-5 on dylibs clang22 builds and images the fixture writers lay out by hand.
foreach(h mkchained mkminos mkrelmeth)
  add_executable(verdict-${h} tests/${h}.c)
  target_include_directories(verdict-${h} PRIVATE src tests)
  target_compile_options(verdict-${h} PRIVATE -O2)
endforeach()
add_executable(verdict-mkbplist tests/mkbplist.c src/resources/bplist.c)
target_include_directories(verdict-mkbplist PRIVATE src/resources)
target_compile_options(verdict-mkbplist PRIVATE -O2)
# platform: host-agnostic -- checks 6 and 7, --recaulk and --executable, and the lookup's parity with a host read.
drydock_add_test(NAME verdict_loads COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_loads_test.sh
  "$<TARGET_FILE:verdict-inventory-driver>" "$<TARGET_FILE:loads-opts-driver>")
set_tests_properties(verdict_loads PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE}")
drydock_add_test(NAME verdict_image COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_image_test.sh
  "$<TARGET_FILE:verdict-mkchained>" "$<TARGET_FILE:verdict-mkminos>" "$<TARGET_FILE:verdict-mkrelmeth>" "${DRYDOCK_DMR}")
set_tests_properties(verdict_image PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE};DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>")
# platform: host-agnostic -- check 9, C++ and Swift runtimes and weak-definition collisions, on images built here.
drydock_add_test(NAME verdict_runtimes COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_runtimes_test.sh)
set_tests_properties(verdict_runtimes PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE}")
drydock_add_test(NAME verdict_members COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_members_test.sh)
set_tests_properties(verdict_members PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE};DRYDOCK_MKBPLIST=$<TARGET_FILE:verdict-mkbplist>")
# platform: host-agnostic -- one cause, one blocker for what only an Electron runtime loads; other-platform ASAR entries.
drydock_add_test(NAME verdict_electron COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_electron_test.sh)
set_tests_properties(verdict_electron PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE}")
if(APPLE)
  # platform: Apple only -- the same under guard malloc, so modern-smoke runs it on the installed arm64 tool.
  drydock_add_test(NAME verdict_walk_gmalloc COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_walk_test.sh)
  set_property(TEST verdict_walk_gmalloc APPEND PROPERTY LABELS macos-only)
  set_tests_properties(verdict_walk_gmalloc PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE};DRYDOCK_VERDICT_GMALLOC=1")
endif()
# platform: host-agnostic -- the proofs on real inputs fetched by digest (tests/data/verdict-inputs.tsv): JavaFX's
# graphics jar against binary-backports' javafx-25 recipe, kotlin-compiler's JNA library, Paseo's Electron app, and
# TaskExplorer 3.1.1 by its counts. A _modern twin of each, labelled macos-only, is what modern-smoke runs on the
# installed arm64 tool.
foreach(p javafx kotlin paseo taskexplorer3 taskexplorer)
  drydock_add_test(NAME verdict_${p} COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_${p}_test.sh)
  set_tests_properties(verdict_${p} PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE}")
  if(APPLE)
    drydock_add_test(NAME verdict_${p}_modern COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_${p}_test.sh)
    set_property(TEST verdict_${p}_modern APPEND PROPERTY LABELS macos-only)
    set_tests_properties(verdict_${p}_modern PROPERTIES ENVIRONMENT "DRYDOCK_VERDICT=${DRYDOCK_VERDICT_EXE}")
  endif()
endforeach()

# vendor/* against the TREE_SHA256 in components/*/version (shasum and find only, so the guest runs it).
drydock_add_test(NAME vendored_trees COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/vendored-trees.sh")

# Hermetic tests for src/uuid.c: the UUID `uuid set stamped` writes, against
# values computed outside it, and how `info` recognizes one.
add_executable(uuid_test tests/uuid_test.c)
target_compile_options(uuid_test PRIVATE -O2 -Wall)
target_link_libraries(uuid_test PRIVATE drydockcore)
drydock_add_test(NAME uuid_test COMMAND uuid_test)

# Hermetic tests for src/codesig.c, and linux/include's SHA-1 beside the platform's.
add_executable(codesig_test tests/codesig_test.c tests/codesig_sha_linux.c)
target_compile_options(codesig_test PRIVATE -O2 -Wall)
target_link_libraries(codesig_test PRIVATE drydockcore)
drydock_add_test(NAME codesig_test COMMAND codesig_test)
# platform: host-agnostic -- drydock-codesign over images built here and never run.
add_executable(codesign_image tests/codesign_image.c)
target_compile_options(codesign_image PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(codesign_image PRIVATE drydockcore)
drydock_add_test(NAME codesign_cli_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/codesign_cli_test.sh)
set_tests_properties(codesign_cli_test PROPERTIES ENVIRONMENT
  "DRYDOCK_CODESIGN=${DRYDOCK_CODESIGN_EXE};DRYDOCK_CODESIGN_IMAGE=$<TARGET_FILE:codesign_image>;DRYDOCK_PATCH_IMAGE=$<TARGET_FILE:patch_image>;DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>")
drydock_macos_test(codesig_sweep_test "10.9's codesign as the oracle, on 10.9's own programs"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/codesig_sweep_test.sh" "${DRYDOCK_BIN}")
drydock_macos_test(codesig_host_test "codesign, dyld and the kernel judge a signed program and dylib"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/codesig_host_test.sh" "${DRYDOCK_BIN}")

add_executable(objc_x86_rel_test tests/objc/x86_rel_test.c $<TARGET_OBJECTS:drydock_objc_core>)
target_include_directories(objc_x86_rel_test PRIVATE src/objc)
set_target_properties(objc_x86_rel_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_compile_options(objc_x86_rel_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(objc_x86_rel_test PRIVATE drydockcore drydock_jansson)
if(NOT APPLE)
  target_compile_definitions(objc_x86_rel_test PRIVATE _XOPEN_SOURCE=700)
endif()
drydock_add_test(NAME objc_x86_rel_test COMMAND objc_x86_rel_test)

# Hermetic tests for src/x86len.c's instruction-length decoder: hand-assembled
# instructions and where their operands lie. tests/x86len_oracle_test.sh
# checks the same decoder against otool over real images.
add_executable(x86len_test tests/x86len_test.c)
target_compile_options(x86len_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(x86len_test PRIVATE drydockcore)
drydock_add_test(NAME x86len_test COMMAND x86len_test)

# The same decoder against 10.9's otool, over every function of a corpus of
# 10.9's own images. Local only: SKIPs (77) where otool or the corpus is absent.
add_executable(x86len_oracle tests/x86len_oracle.c)
target_compile_options(x86len_oracle PRIVATE -O2 -Wall -Wextra)
target_link_libraries(x86len_oracle PRIVATE drydockcore)
drydock_macos_test(x86len_oracle_test "10.9's otool over a corpus of 10.9's own images"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/x86len_oracle_test.sh" "$<TARGET_FILE_DIR:x86len_oracle>")
set_tests_properties(x86len_oracle_test PROPERTIES SKIP_RETURN_CODE 77)

# Hermetic tests for src/script.c's tokenizer: hand-written script text and
# the field vector it must produce, so no fixture file is needed -- same
# reasoning as trie_test. The quoting cases are exactly the shapes
# compat/translate.sh's mt_quote emits, so the generator and the parser cannot
# drift.
add_executable(script_test tests/script_test.c)
target_compile_options(script_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(script_test PRIVATE drydockcore)
drydock_add_test(NAME script_test COMMAND script_test)
# test_error_message_quoting_survives_the_free (a use-after-free regression
# test) does not reliably fail on a plain run -- libc's allocator
# typically leaves a freed block's bytes untouched until reused, so the
# use-after-free read often still returns the original text by luck.
# MallocScribble=1 overwrites every freed block with 0x55 on free, so ctest
# actually exercises the regression this test exists to catch.
set_tests_properties(script_test PROPERTIES ENVIRONMENT MallocScribble=1)

# Hermetic tests for src/arch_names.c and src/fat.c's mfat_rewrite: fat
# containers built in the test from plain-byte slices, so no fixture file is
# needed. MallocScribble for the same reason as script_test: mfat_rewrite
# frees every split buffer on every path, and a use-after-free there reads
# garbage rather than crashing unless freed memory is scribbled.
add_executable(fat_test tests/fat_test.c)
target_compile_options(fat_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(fat_test PRIVATE drydockcore)
drydock_add_test(NAME fat_test COMMAND fat_test)
set_tests_properties(fat_test PROPERTIES ENVIRONMENT "MallocScribble=1;DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>")

# dd_sha256_hex against the FIPS 180-2 vectors; it moved here from
# drydock-resources so drydock-patch hashes with the same code.
add_executable(sha256hex_test tests/sha256hex_test.c)
target_compile_options(sha256hex_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(sha256hex_test PRIVATE drydockcore)
drydock_add_test(NAME sha256hex_test COMMAND sha256hex_test)

# src/macho_walk.c over images built in memory (32- and 64-bit); no fixtures.
add_executable(macho_walk_test tests/macho_walk_test.c)
target_compile_options(macho_walk_test PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(macho_walk_test PRIVATE drydockcore)
drydock_add_test(NAME macho_walk_test COMMAND macho_walk_test)

# src/patch_manifest.c: every refusal, and a good manifest, written to a temp dir.
add_executable(patch_manifest_test tests/patch_manifest_test.c)
target_compile_options(patch_manifest_test PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(patch_manifest_test PRIVATE drydockcore)
drydock_add_test(NAME patch_manifest_test COMMAND patch_manifest_test)

# src/patch_engine.c: dp_run over fat (via makefat) and thin images under a
# temp --root, with manifests and hashes made by the test.
add_executable(patch_engine_test tests/patch_engine_test.c)
target_compile_options(patch_engine_test PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(patch_engine_test PRIVATE drydockcore)
drydock_add_test(NAME patch_engine_test COMMAND patch_engine_test)
set_tests_properties(patch_engine_test PROPERTIES ENVIRONMENT "DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>")

# drydock-patch end to end: a tiny image writer, then the verbs over thin and fat targets under a temp --root.
# platform: host-agnostic -- the images are built here and never run.
add_executable(patch_image tests/patch_image.c)
target_include_directories(patch_image PRIVATE src)
target_compile_options(patch_image PRIVATE -O2 -Wall -Wextra -Werror)
drydock_add_test(NAME patch_cli_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/patch_cli_test.sh)
set_tests_properties(patch_cli_test PROPERTIES SKIP_RETURN_CODE 77
  ENVIRONMENT "DRYDOCK_PATCH=${DRYDOCK_PATCH_EXE};DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>;DRYDOCK_PATCH_IMAGE=$<TARGET_FILE:patch_image>")
# platform: host-agnostic -- tests/patch/originals.txt and apple-packages.txt, offline: well formed, and every row's BASE-SHA256 is its manifest's base.
drydock_add_test(NAME patch_originals_table_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/patch_originals_table_test.sh)
# platform: host-agnostic -- drydock-patch on Apple's stock originals (DRYDOCK_PATCH_ORIGINALS, outside the repo), under
# a temp --root; skips (77) without them, or with any not at its base. The 10.9 guest job passes / and
# DRYDOCK_PATCH_REQUIRE_ORIGINALS=1: copies of the guest's own files, which must be at base, and run there it must pass.
# The linux job allows its skip by its exact reason.
drydock_add_test(NAME patch_equivalence_test COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/patch_equivalence_test.sh)
set_tests_properties(patch_equivalence_test PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "DRYDOCK_PATCH=${DRYDOCK_PATCH_EXE}")
set_property(TEST patch_equivalence_test APPEND PROPERTY LABELS apple-originals)

# Hermetic tests for src/edit.c's execution model -- statements apply in
# order, a failure part-way writes nothing, a dry run writes nothing but still
# verifies -- against a synthetic image built by hand, same reasoning as
# linkedit_test. It writes that image into a mkdtemp directory because me_run
# takes a path. MallocScribble=1 for the reason script_test has it, applied to
# this module's own hazard: the image buffer is reallocated between
# statements (a header grow, `fixups set classic`'s room to
# append), and a pointer kept across one would still read the old bytes by
# luck on a plain run.
add_executable(edit_test tests/edit_test.c)
target_compile_options(edit_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(edit_test PRIVATE drydockcore)
drydock_add_test(NAME edit_test COMMAND edit_test)
set_tests_properties(edit_test PROPERTIES ENVIRONMENT MallocScribble=1)

add_executable(symrename_test tests/symrename_test.c)
target_compile_options(symrename_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(symrename_test PRIVATE drydockcore)
drydock_add_test(NAME symrename_test COMMAND symrename_test)
set_tests_properties(symrename_test PROPERTIES ENVIRONMENT MallocScribble=1)

add_executable(vnodeop_test tests/vnodeop_test.c)
target_compile_options(vnodeop_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(vnodeop_test PRIVATE drydockcore)
drydock_add_test(NAME vnodeop_test COMMAND vnodeop_test)
set_tests_properties(vnodeop_test PROPERTIES ENVIRONMENT MallocScribble=1)

add_executable(vnodeop_wrap_test tests/vnodeop_wrap_test.c)
target_compile_options(vnodeop_wrap_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(vnodeop_wrap_test PRIVATE drydockcore)
drydock_add_test(NAME vnodeop_wrap_test COMMAND vnodeop_wrap_test)
set_tests_properties(vnodeop_wrap_test PROPERTIES ENVIRONMENT MallocScribble=1)

add_executable(archive_test tests/archive_test.c)
target_compile_options(archive_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(archive_test PRIVATE drydockcore)
drydock_add_test(NAME archive_test COMMAND archive_test)
set_tests_properties(archive_test PROPERTIES ENVIRONMENT MallocScribble=1)

# archive_test again with src/archive.c itself under AddressSanitizer, where the
# compiler has it (10.9's clang does not) and a sanitized binary runs on this host.
include(CheckCCompilerFlag)
include("${CMAKE_CURRENT_SOURCE_DIR}/build/drydock-check-runs.cmake")
set(CMAKE_REQUIRED_LINK_OPTIONS -fsanitize=address)
check_c_compiler_flag(-fsanitize=address DRYDOCK_HAVE_ASAN)
if(DRYDOCK_HAVE_ASAN)
  set(CMAKE_REQUIRED_FLAGS -fsanitize=address)
  drydock_check_runs("int main(void) { return 0; }" DRYDOCK_ASAN_RUNS)
  unset(CMAKE_REQUIRED_FLAGS)
endif()
unset(CMAKE_REQUIRED_LINK_OPTIONS)
if(DRYDOCK_HAVE_ASAN AND DRYDOCK_ASAN_RUNS)
  add_executable(archive_asan_test tests/archive_test.c src/archive.c src/symrename.c src/image.c)
  target_include_directories(archive_asan_test PRIVATE src)
  target_compile_options(archive_asan_test PRIVATE -O1 -g -fsanitize=address -fno-omit-frame-pointer)
  target_link_options(archive_asan_test PRIVATE -fsanitize=address)
  drydock_add_test(NAME archive_asan_test COMMAND archive_asan_test)
  foreach(d graph chains rez bplist keyed)
    add_executable(resources-${d}-asan-driver tests/resources/fixtures/${d}-driver.c ${DRYDOCK_RESOURCES_SOURCES}
                   $<TARGET_OBJECTS:drydock_objc_core>)
    target_include_directories(resources-${d}-asan-driver PRIVATE src/resources src/objc)
    set_target_properties(resources-${d}-asan-driver PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
    target_compile_options(resources-${d}-asan-driver PRIVATE -O1 -g -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(resources-${d}-asan-driver PRIVATE -fsanitize=address)
    target_link_libraries(resources-${d}-asan-driver PRIVATE drydockcore drydock_jansson)
    if(NOT APPLE)
      target_compile_definitions(resources-${d}-asan-driver PRIVATE _XOPEN_SOURCE=700)
    endif()
  endforeach()
  add_executable(objc-inline-asan-driver tests/objc/fixtures/inline-driver.c src/objc/dwarf-info.c src/objc/dsym.c)
  target_include_directories(objc-inline-asan-driver PRIVATE src/objc)
  set_target_properties(objc-inline-asan-driver PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
  target_compile_options(objc-inline-asan-driver PRIVATE -O1 -g -fsanitize=address -fno-omit-frame-pointer -Wall)
  target_link_options(objc-inline-asan-driver PRIVATE -fsanitize=address)
  target_link_libraries(objc-inline-asan-driver PRIVATE drydockcore)
  if(NOT APPLE)
    target_compile_definitions(objc-inline-asan-driver PRIVATE _XOPEN_SOURCE=700)
  endif()
  drydock_add_test(NAME objc_inline_map_asan COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/objc/objc-inline-map-test.sh)
  set_tests_properties(objc_inline_map_asan PROPERTIES TIMEOUT 3600 ENVIRONMENT
    "DRYDOCK_OBJC_INLINE_DRIVER=$<TARGET_FILE:objc-inline-asan-driver>;DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>;SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
  drydock_add_test(NAME resources_nibarchive_asan COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/nibarchive-test.sh)
  set_tests_properties(resources_nibarchive_asan PROPERTIES
    ENVIRONMENT "DRYDOCK_RESOURCES_GRAPH_DRIVER=$<TARGET_FILE:resources-graph-asan-driver>")
  drydock_add_test(NAME resources_chains_asan COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/chains-test.sh)
  set_tests_properties(resources_chains_asan PROPERTIES ENVIRONMENT
    "DRYDOCK_RESOURCES_CHAINS_DRIVER=$<TARGET_FILE:resources-chains-asan-driver>;DRYDOCK_RESOURCES_GRAPH_DRIVER=$<TARGET_FILE:resources-graph-asan-driver>;SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
  drydock_add_test(NAME resources_bplist_asan COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/bplist-test.sh)
  set_tests_properties(resources_bplist_asan PROPERTIES
    ENVIRONMENT "DRYDOCK_RESOURCES_BPLIST_DRIVER=$<TARGET_FILE:resources-bplist-asan-driver>")
  drydock_add_test(NAME resources_rez_asan COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/rez-test.sh)
  set_tests_properties(resources_rez_asan PROPERTIES ENVIRONMENT
    "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE};DRYDOCK_RESOURCES_REZ_DRIVER=$<TARGET_FILE:resources-rez-asan-driver>")
  drydock_add_test(NAME resources_keyed_asan COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/resources/keyed-test.sh)
  set_tests_properties(resources_keyed_asan PROPERTIES ENVIRONMENT
    "DRYDOCK_RESOURCES=${DRYDOCK_RESOURCES_EXE};DRYDOCK_RESOURCES_KEYED_DRIVER=$<TARGET_FILE:resources-keyed-asan-driver>;DRYDOCK_RESOURCES_BPLIST_DRIVER=$<TARGET_FILE:resources-bplist-driver>")
  add_executable(drydock-xcode-asan cli/drydock-xcode.c src/xcode/plist_dump.c src/xcode/pbxproj.c src/xcode/write_inputs.c
  src/xcode/write_export.c src/xcode/nsorder.c src/xcode/xcconfig.c src/xcode/settings.c src/xcode/defaults.c src/xcode/flags.c
  src/xcode/hmap.c src/xcode/describe.c src/xcode/refusals.c src/atomic_write.c
  src/resources/asciiplist.c src/resources/bplist.c)
  target_include_directories(drydock-xcode-asan PRIVATE src src/resources src/xcode)
  set_target_properties(drydock-xcode-asan PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
  target_compile_options(drydock-xcode-asan PRIVATE -O1 -g -fsanitize=address -fno-omit-frame-pointer -Wall -Wextra)
  target_link_options(drydock-xcode-asan PRIVATE -fsanitize=address)
  if(NOT APPLE)
    target_compile_definitions(drydock-xcode-asan PRIVATE _XOPEN_SOURCE=700)
  endif()
  drydock_add_test(NAME xcode_plist_asan COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
    sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/plist_test.sh")
  set_tests_properties(xcode_plist_asan PROPERTIES TIMEOUT 300 ENVIRONMENT "DRYDOCK_XCODE=$<TARGET_FILE:drydock-xcode-asan>")
  foreach(cmd inputs export xcconfig settings defaults flags hmap describe iterm2_tables)
    drydock_add_test(NAME xcode_${cmd}_asan COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
      sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/${cmd}_test.sh")
    set_tests_properties(xcode_${cmd}_asan PROPERTIES TIMEOUT 600 ENVIRONMENT
      "DRYDOCK_XCODE=$<TARGET_FILE:drydock-xcode-asan>")
  endforeach()
  # drydock-verdict-asan: drydock-verdict with every library it links compiled again, under ASan and UBSan, where
  # such a build runs. Each library's twin copies its sources, includes, definitions and options.
  set(CMAKE_REQUIRED_LINK_OPTIONS -fsanitize=address,undefined)
  set(CMAKE_REQUIRED_FLAGS -fsanitize=address,undefined)
  drydock_check_runs("int main(void) { return 0; }" DRYDOCK_ASAN_UBSAN_RUNS)
  unset(CMAKE_REQUIRED_FLAGS)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
endif()
if(DRYDOCK_HAVE_ASAN AND DRYDOCK_ASAN_RUNS AND DRYDOCK_ASAN_UBSAN_RUNS)
  # Not nonnull-attribute: it flags qsort, bsearch and memcpy handed NULL with a count of 0, which C2y defines and
  # which reads nothing; with a count above 0 the read itself is ASan's to catch.
  set(DRYDOCK_SANITIZE -O1 -g -fsanitize=address,undefined -fno-sanitize=nonnull-attribute -fno-sanitize-recover=undefined
    -fno-omit-frame-pointer)
  # codesig_test again, with what signs, packs and grows under both sanitizers: it reads hostile images. A grow reads
  # words where the image puts them, aligned or not, as every host the tools run on allows.
  add_library(codesig_asan_grow OBJECT src/grow.c src/linkedit.c src/linkedit_order.c src/linkedit_pack.c src/hdrref.c
    src/rebase.c src/trie.c src/uleb.c src/uuid.c src/x86len.c)
  target_include_directories(codesig_asan_grow PRIVATE src)
  target_compile_options(codesig_asan_grow PRIVATE ${DRYDOCK_SANITIZE} -fno-sanitize=alignment)
  add_executable(codesig_asan_test tests/codesig_test.c tests/codesig_sha_linux.c src/codesig.c src/image.c
    $<TARGET_OBJECTS:codesig_asan_grow>)
  target_include_directories(codesig_asan_test PRIVATE src)
  target_compile_definitions(codesig_asan_test PRIVATE
    DRYDOCK_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} DRYDOCK_VERSION_MINOR=${PROJECT_VERSION_MINOR})
  target_link_libraries(codesig_asan_test PRIVATE drydockcore)
  target_compile_options(codesig_asan_test PRIVATE ${DRYDOCK_SANITIZE})
  target_link_options(codesig_asan_test PRIVATE -fsanitize=address,undefined)
  drydock_add_test(NAME codesig_asan_test COMMAND codesig_asan_test)
  # The framework is a stranger's file. drydockcore stays as it is, but for the slice table's reader.
  add_executable(electron_framework_asan_test tests/electron_framework_test.c src/electron/framework.c
    src/electron/content.c src/electron/hfsname.c src/fat.c src/arch_names.c)
  target_include_directories(electron_framework_asan_test PRIVATE src)
  set_target_properties(electron_framework_asan_test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
  if(NOT APPLE)
    target_compile_definitions(electron_framework_asan_test PRIVATE _DEFAULT_SOURCE _XOPEN_SOURCE=700)
  endif()
  target_compile_options(electron_framework_asan_test PRIVATE ${DRYDOCK_SANITIZE} -Wall -Wextra)
  target_link_libraries(electron_framework_asan_test PRIVATE drydock_jansson drydockcore)
  target_link_options(electron_framework_asan_test PRIVATE -fsanitize=address,undefined)
  drydock_add_test(NAME electron_framework_asan_test COMMAND electron_framework_asan_test
    "${CMAKE_CURRENT_SOURCE_DIR}/reference/electron")
  function(drydock_sanitized_copy from to)
    foreach(p INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS C_STANDARD C_EXTENSIONS)
      get_target_property(v ${from} ${p})
      if(NOT "${v}" MATCHES "-NOTFOUND$")
        set_property(TARGET ${to} PROPERTY ${p} "${v}")
      endif()
    endforeach()
    target_compile_options(${to} PRIVATE ${DRYDOCK_SANITIZE} -Wno-error)
    get_target_property(deps ${from} LINK_LIBRARIES)
    foreach(d IN LISTS deps)
      if(TARGET ${d})
        target_link_libraries(${to} PRIVATE ${d}_asan)
      endif()
    endforeach()
  endfunction()
  set(twins)
  foreach(l IN LISTS DRYDOCK_VERDICT_LIBS)
    if(TARGET ${l})
      get_target_property(src ${l} SOURCES)
      add_library(${l}_asan OBJECT ${src})
      drydock_sanitized_copy(${l} ${l}_asan)
      list(APPEND twins ${l}_asan)
    else()
      list(APPEND twins ${l})
    endif()
  endforeach()
  add_executable(drydock-verdict-asan cli/drydock-verdict.c)
  drydock_sanitized_copy(drydock-verdict drydock-verdict-asan)
  target_link_libraries(drydock-verdict-asan PRIVATE ${twins})
  target_link_options(drydock-verdict-asan PRIVATE -fsanitize=address,undefined)
  add_executable(verdict_run_asan_test tests/verdict_run_test.c)
  drydock_sanitized_copy(verdict_run_test verdict_run_asan_test)
  target_link_libraries(verdict_run_asan_test PRIVATE ${twins})
  target_link_options(verdict_run_asan_test PRIVATE -fsanitize=address,undefined)
  drydock_add_test(NAME verdict_run_asan
    COMMAND sh -c "ROOT=\"\$0\"; . \"\$ROOT/tests/lib/toolchain.sh\" && exec \"\$1\" \"\$ROOT\""
            "${CMAKE_CURRENT_SOURCE_DIR}" "$<TARGET_FILE:verdict_run_asan_test>")
  set_tests_properties(verdict_run_asan PROPERTIES TIMEOUT 1800 ENVIRONMENT "SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
  set(san "DRYDOCK_VERDICT=$<TARGET_FILE:drydock-verdict-asan>")
  foreach(l drydock_electron_app drydock_electron_core)
    get_target_property(src ${l} SOURCES)
    add_library(${l}_asan OBJECT ${src})
    drydock_sanitized_copy(${l} ${l}_asan)
  endforeach()
  add_executable(drydock-electron-asan cli/drydock-electron.c)
  drydock_sanitized_copy(drydock-electron drydock-electron-asan)
  target_link_libraries(drydock-electron-asan PRIVATE ${CMAKE_DL_LIBS})
  target_link_options(drydock-electron-asan PRIVATE -fsanitize=address,undefined)
  drydock_add_test(NAME electron_analyze_asan_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
    sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/electron_analyze_test.sh")
  set_tests_properties(electron_analyze_asan_test PROPERTIES TIMEOUT 5400
    ENVIRONMENT "DRYDOCK_ELECTRON=$<TARGET_FILE:drydock-electron-asan>")
  # The sweep's positive control, built each way: a child that dies of a UBSan fault only when sanitized.
  add_executable(verdict-sancontrol tests/verdict_sancontrol.c)
  add_executable(verdict-sancontrol-asan tests/verdict_sancontrol.c)
  target_compile_options(verdict-sancontrol-asan PRIVATE ${DRYDOCK_SANITIZE})
  target_link_options(verdict-sancontrol-asan PRIVATE -fsanitize=address,undefined)
  set(asan_test sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_asan_test.sh)
  # platform: host-agnostic -- every committed walk and verdict fixture, then each verdict test's own trees.
  drydock_add_test(NAME verdict_asan COMMAND ${asan_test})
  drydock_add_test(NAME verdict_walk_asan COMMAND ${asan_test} sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_walk_test.sh)
  drydock_add_test(NAME verdict_core_asan COMMAND ${asan_test} sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_core_test.sh
    "${DRYDOCK_BIN}" "$<TARGET_FILE:verdict-inventory-driver>")
  drydock_add_test(NAME verdict_loads_asan COMMAND ${asan_test} sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_loads_test.sh
    "$<TARGET_FILE:verdict-inventory-driver>" "$<TARGET_FILE:loads-opts-driver>")
  drydock_add_test(NAME verdict_image_asan COMMAND ${asan_test} sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_image_test.sh
    "$<TARGET_FILE:verdict-mkchained>" "$<TARGET_FILE:verdict-mkminos>" "$<TARGET_FILE:verdict-mkrelmeth>" "${DRYDOCK_DMR}")
  set_tests_properties(verdict_image_asan PROPERTIES ENVIRONMENT "${san};DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>")
  drydock_add_test(NAME verdict_objc_asan COMMAND ${asan_test} sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_objc_test.sh)
  set_tests_properties(verdict_objc_asan PROPERTIES ENVIRONMENT
    "${san};DRYDOCK_MAKEFAT=$<TARGET_FILE:makefat>;SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}")
  foreach(t runtimes members electron)
    drydock_add_test(NAME verdict_${t}_asan COMMAND ${asan_test} sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/verdict_${t}_test.sh)
  endforeach()
  foreach(t walk core loads runtimes electron)
    set_tests_properties(verdict_${t}_asan PROPERTIES ENVIRONMENT "${san}")
  endforeach()
  set_tests_properties(verdict_members_asan PROPERTIES ENVIRONMENT "${san};DRYDOCK_MKBPLIST=$<TARGET_FILE:verdict-mkbplist>")
  set_tests_properties(verdict_asan PROPERTIES ENVIRONMENT
    "${san};DRYDOCK_VERDICT_PLAIN=${DRYDOCK_VERDICT_EXE};DRYDOCK_SANCONTROL=$<TARGET_FILE:verdict-sancontrol-asan>;DRYDOCK_SANCONTROL_PLAIN=$<TARGET_FILE:verdict-sancontrol>")
  foreach(t verdict_asan verdict_walk_asan verdict_core_asan verdict_loads_asan verdict_image_asan verdict_objc_asan
            verdict_runtimes_asan verdict_members_asan verdict_electron_asan)
    set_tests_properties(${t} PROPERTIES TIMEOUT 1800)
  endforeach()
endif()

# Hermetic tests for src/linkedit.c's ml_bump_all: a synthetic
# image built by hand via mi_wrap, so no fixture file is needed -- same
# reasoning as trie_test.
add_executable(linkedit_test tests/linkedit_test.c)
target_compile_options(linkedit_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(linkedit_test PRIVATE drydockcore)
drydock_add_test(NAME linkedit_test COMMAND linkedit_test)

# Hermetic tests for src/linkedit_order.c and src/linkedit_pack.c, on
# tests/linkedit_fixture.h's hand-built images.
add_executable(linkedit_order_test tests/linkedit_order_test.c)
target_compile_options(linkedit_order_test PRIVATE -O2 -Wall -Wextra -Wno-unused-function)
target_link_libraries(linkedit_order_test PRIVATE drydockcore)
drydock_add_test(NAME linkedit_order_test COMMAND linkedit_order_test
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(linkedit_order_test PROPERTIES ENVIRONMENT MallocScribble=1)

# 10.9's own codesign_allocate as the oracle for linkedit_order_test's
# expectations. It SKIPs anywhere else, CI included.
add_executable(mklinkedit tests/mklinkedit.c)
target_compile_options(mklinkedit PRIVATE -O2 -Wall -Wextra -Wno-unused-function)
drydock_macos_test(codesign_order_test "10.9's codesign_allocate as the oracle"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/codesign_order_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(codesign_order_test PROPERTIES SKIP_RETURN_CODE 77)

# Hermetic tests for src/relations.c: hand-built images, no fixture file, so
# liveness never depends on what the host linker emits -- the dependence that
# made cli_test's build-version fixtures pass here and fail on the cross runner.
add_executable(relations_test tests/relations_test.c)
target_compile_options(relations_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(relations_test PRIVATE drydockcore)
drydock_add_test(NAME relations_test COMMAND relations_test)

add_executable(binddata_test tests/binddata_test.c)
target_compile_options(binddata_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(binddata_test PRIVATE drydockcore)
drydock_add_test(NAME binddata_test COMMAND binddata_test
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixture.macho")

# Hermetic tests for src/objc_meth.c, against tests/relmeth_fixture.h's
# hand-built image.
add_executable(objc_meth_test tests/objc_meth_test.c)
target_compile_options(objc_meth_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(objc_meth_test PRIVATE drydockcore)
drydock_add_test(NAME objc_meth_test COMMAND objc_meth_test)
set_tests_properties(objc_meth_test PROPERTIES ENVIRONMENT MallocScribble=1)

# Hermetic tests for src/rebase.c, against rebase streams assembled byte by
# byte. tests/rebase_oracle_test.sh checks the same decoder against dyldinfo.
add_executable(rebase_test tests/rebase_test.c)
target_compile_options(rebase_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(rebase_test PRIVATE drydockcore)
drydock_add_test(NAME rebase_test COMMAND rebase_test)
set_tests_properties(rebase_test PROPERTIES ENVIRONMENT MallocScribble=1)

# The same decoder against 10.9's dyldinfo, slot for slot, over every x86_64
# dylib under /usr/lib. Local only: SKIPs (77) where dyldinfo or those dylibs
# are absent.
add_executable(rebase_oracle tests/rebase_oracle.c)
target_compile_options(rebase_oracle PRIVATE -O2 -Wall -Wextra)
target_link_libraries(rebase_oracle PRIVATE drydockcore)
drydock_macos_test(rebase_oracle_test "10.9's dyldinfo over 10.9's own dylibs"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/rebase_oracle_test.sh" "$<TARGET_FILE_DIR:rebase_oracle>")
set_tests_properties(rebase_oracle_test PROPERTIES SKIP_RETURN_CODE 77)

# Raised copies of every x86_64 dylib and bundle 10.9 ships, and what the
# grow's oracles say of each original, each held to a table in tests/data/.
# Local only: SKIP (77) anywhere but the 10.9 build the tables were measured on.
add_executable(raise_corpus tests/raise_corpus.c)
target_compile_options(raise_corpus PRIVATE -O2 -Wall -Wextra)
target_link_libraries(raise_corpus PRIVATE drydockcore)
drydock_macos_test(raise_corpus_test "10.9's own dylibs and bundles, and the tables measured from them"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/raise_corpus_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(raise_corpus_test PROPERTIES SKIP_RETURN_CODE 77)
drydock_macos_test(raise_oracle_counts_test "10.9's own dylibs and bundles, and the tables measured from them"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/raise_oracle_counts_test.sh" "$<TARGET_FILE_DIR:raise_corpus>")
set_tests_properties(raise_oracle_counts_test PROPERTIES SKIP_RETURN_CODE 77)
# Raised copies of 10.9's libraries, run by its programs. SKIPs (77) off 10.9.
drydock_macos_test(raise_runs_test "10.9's own libraries, raised and run by its programs"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/raise_runs_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(raise_runs_test PROPERTIES SKIP_RETURN_CODE 77)
# Mantle from ~/Downloads/OpenCode.app, taken to classic fixups, given a load
# command it has no room for (a raise) and a 120-byte rpath, on copies.
# Local only: SKIP (77) where the app or its x86_64 slice is absent.
drydock_macos_test(mantle_raise_test "a Mach-O app on this Mac, raised and run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/mantle_raise_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(mantle_raise_test PROPERTIES SKIP_RETURN_CODE 77)
set_property(TEST mantle_raise_test APPEND PROPERTY LABELS not-in-guest)
# Edited dylibs and programs, stale, stripped and re-signed, run on arm64.
# SKIPs (77) anywhere but Apple Silicon; CI's runner is one.
drydock_macos_test(apple_silicon_signing_test "codesign on Apple Silicon"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/apple_silicon_signing_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(apple_silicon_signing_test PROPERTIES SKIP_RETURN_CODE 77)
# A dylib, a bundle and an address-gap dylib built here, raised by one page and
# by two, and run beside the originals. Hermetic: it runs on CI.
drydock_macos_test(raise_rich_test "dylibs and bundles built with clang22 and ld64.lld, then run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/raise_rich_test.sh" "${DRYDOCK_BIN}")
# What src/hdrref.c's jump-table rule changes over 10.9's own Mach-Os: one
# helper holds hdrref.c twice, the second without the rule and its external
# names prefixed so both link. SKIPs (77) off 10.9.
add_library(hdrref_norule OBJECT src/hdrref.c)
target_include_directories(hdrref_norule PRIVATE src)
target_compile_definitions(hdrref_norule PRIVATE MHR_NO_TABLE_RULE
  mhr_scan_code=mhr_nr_scan_code mhr_scan=mhr_nr_scan mhr_scan_range=mhr_nr_scan_range
  mhr_confirm_each=mhr_nr_confirm_each mhr_confirm=mhr_nr_confirm)
target_compile_options(hdrref_norule PRIVATE -O2 -Wall -Wno-unused-function -Wno-unused-variable)
add_executable(hdrref_ab tests/hdrref_ab.c $<TARGET_OBJECTS:hdrref_norule>)
target_compile_options(hdrref_ab PRIVATE -O2 -Wall -Wextra)
target_link_libraries(hdrref_ab PRIVATE drydockcore)
drydock_macos_test(hdrref_table_rule_test "10.9's own Mach-O images"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/hdrref_table_rule_test.sh" "$<TARGET_FILE_DIR:hdrref_ab>")
set_tests_properties(hdrref_table_rule_test PROPERTIES SKIP_RETURN_CODE 77)

# Hermetic tests for src/atomic_write.c's wa_write_new, in a scratch
# directory under $TMPDIR: it never writes its input, it writes its output
# whole or not at all, and the output carries the input's metadata.
# MallocScribble for the same reason as script_test: wa_write_new and its
# helpers free the temp-path and xattr buffers on every path, and a
# use-after-free there reads garbage rather than crashing unless freed
# memory is scribbled.
add_executable(atomic_write_test tests/atomic_write_test.c)
target_compile_options(atomic_write_test PRIVATE -O2 -Wall -Wextra)
target_link_libraries(atomic_write_test PRIVATE drydockcore)
drydock_add_test(NAME atomic_write_test COMMAND atomic_write_test)
set_tests_properties(atomic_write_test PROPERTIES ENVIRONMENT MallocScribble=1)

# Fixture helpers, not tests: build and inspect a fat container without
# system lipo, whose accepted architectures are not the suites' to pin.
# Built beside drydock-macho-rewrite so every CLI suite finds them in the directory it is
# already given.
add_executable(makefat tests/makefat.c)
add_executable(fatcheck tests/fatcheck.c)
target_compile_options(makefat PRIVATE -O2 -Wall -Wextra)
target_compile_options(fatcheck PRIVATE -O2 -Wall -Wextra)
add_executable(mkkext tests/mkkext.c)
target_compile_options(mkkext PRIVATE -O2 -Wall -Wextra)

# Builds real dylibs, rewrites a real executable, and RUNS it -- a wrong library
# ordinal shows up as a dyld failure rather than a silent mis-binding. Now
# matches chained-fixups.sh/characterize.sh/cli_test.sh/leaf-tool-crashes.sh:
# passed the bindir so it runs the change_dylib and fix_macho wrappers CMake
# actually staged (and the drydock-macho-rewrite under them), instead of compiling its own
# copies from a hand-enumerated source list that had to be kept in sync with
# drydockcore by hand -- it still builds drydock-macho-rewrite from source, deriving
# the list from a glob, and copies the two wrappers beside it, when run
# standalone with no bindir argument.
drydock_macos_test(change_dylib_test "Mach-O fixtures built with clang22 and ld64.lld, read with llvm-otool and llvm-nm, then run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/change_dylib_test.sh" "${DRYDOCK_BIN}")

# Build equivalence. The tool binaries can never match across a 2014 clang and a
# 2026 one, so comparing them is the wrong invariant. These tools are
# deterministic file transformers, so pin what they PRODUCE: run the pipeline
# over a committed fixture and compare the digest. Native-on-10.9 and
# cross-from-a-modern-host must agree, which is the equivalence claim made
# checkable rather than asserted.
# Covers patch_macho's chained-fixups conversion, which the characterization
# above cannot: its fixture is 10.9-built and has no chained fixups to convert.
# SKIPs (77) on hosts that cannot emit them -- 10.9 included -- so it is real
# coverage on a modern host and an honest no-op on the target.
drydock_macos_test(chained_fixups "a linker that emits chained fixups, and otool"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/chained-fixups.sh" "${DRYDOCK_BIN}")
set_tests_properties(chained_fixups PROPERTIES SKIP_RETURN_CODE 77)

drydock_add_test(NAME characterize
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/characterize.sh" "${DRYDOCK_BIN}" check)
drydock_add_test(NAME installed_layout_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/installed_layout_test.sh" "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}")
# platform: host-agnostic -- mandoc on the committed pages; a skip, exit 77, where no mandoc is found.
drydock_add_test(NAME manpage_lint_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/manpage_lint_test.sh" "${CMAKE_CURRENT_SOURCE_DIR}/man")

drydock_add_test(NAME release_workflow_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/release_workflow_test.sh")
set_property(TEST release_workflow_test APPEND PROPERTY ENVIRONMENT
  "DRYDOCK_BUILD_DIR=${CMAKE_BINARY_DIR}" "DRYDOCK_CTEST=${CMAKE_CTEST_COMMAND}")

# The pins bot's script, against a file:// release; it finds shipyard's fetch helpers through build/msc.sh.
drydock_add_test(NAME linux_pin_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/linux_pin_test.sh")
set_property(TEST linux_pin_test APPEND PROPERTY LABELS not-in-guest)
set_tests_properties(linux_pin_test PROPERTIES ENVIRONMENT "SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}" SKIP_RETURN_CODE 77)

# platform: needs git and a checkout, so not in the guest, whose git is a Command Line Tools stub; SKIPs (77) elsewhere
#           without them.
drydock_add_test(NAME no_superpowers_citations_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/no_superpowers_citations_test.sh")
set_property(TEST no_superpowers_citations_test APPEND PROPERTY LABELS not-in-guest)
set_tests_properties(no_superpowers_citations_test PROPERTIES SKIP_RETURN_CODE 77)

# platform: host-agnostic -- reads tests/ and this build's CTestTestfile.cmake, and runs a trap under sh and bash.
drydock_add_test(NAME runs_to_end_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/runs_to_end_test.sh" "${CMAKE_CURRENT_BINARY_DIR}/CTestTestfile.cmake")

# The same bot's Jansson step, against a file:// codeload tree and a scratch git upstream.
drydock_add_test(NAME jansson_pin_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/jansson_pin_test.sh")
set_property(TEST jansson_pin_test APPEND PROPERTY LABELS not-in-guest)
set_tests_properties(jansson_pin_test PROPERTIES ENVIRONMENT "SHIPYARD_SCRIPTS=${MavericksShipyard_SCRIPTS}" SKIP_RETURN_CODE 77)

# drydock-macho-rewrite's own CLI: --capabilities plus each verb it implements. Builds its own
# fixtures (FIXTURE_FLAGS = -mmacosx-version-min=10.9, same reasoning as
# change_dylib_test.sh) rather than reading tests/fixture.macho, so no
# WORKING_DIRECTORY is needed -- everything it needs is the bindir, passed the
# same way chained_fixups passes patch_macho's.
drydock_macos_test(cli_test "Mach-O fixtures built with clang22 and ld64.lld, read with llvm-otool, llvm-nm and llvm-lipo, and codesign_allocate, then run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh" sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_test.sh" "${DRYDOCK_BIN}")

# compat/translate.sh: one assertion per translation from an old tool's grammar
# to drydock-macho-rewrite's, pinning the EXACT emitted command line. Text only -- it never
# runs drydock-macho-rewrite on a file; whether the emitted commands produce the same BYTES is
# tests/compat-sweep.sh's job, and that one is run by hand (it needs both
# families of binaries and takes minutes), with its result committed as
# tests/compat-matrix.tsv. The bindir is here for one thing: the last block
# checks every verb/op/KIND the translator can emit against
# `drydock-macho-rewrite --capabilities`, rather than assuming they agree.
drydock_add_test(NAME translate_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/translate_test.sh" "${DRYDOCK_BIN}")

# The six /bin/sh wrappers' own behaviour: the grammar each translates, the
# exit codes it maps back to the C tool's, and the stdout it reshapes. Sits
# between translate_test (which pins the emitted TEXT and never runs drydock-macho-rewrite on
# a file) and known_callers (which replays the real callers end to end); every
# assertion in it names the divergence it closes, which compat/README.md
# records. Also parses every wrapper under /bin/sh AND /bin/ksh, the same
# second-shell cross-check translate_test does.
drydock_macos_test(wrapper_test "Mach-O fixtures built with clang22 and ld64.lld, BSD stat, and running them"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/wrapper_test.sh" "${DRYDOCK_BIN}")

# THE GATE for the wrappers: every known caller of the six historical tools,
# replayed end to end against them. A wrapper that passes the test suite but
# breaks a real caller is a failure, so the argument sweep is discovery and
# these replays are decisive. Each pipeline's result is pinned to the SHA-256
# the C binaries built from the last commit carrying all six
# compat/*.c files produced from tests/fixture.macho on real 10.9, the same
# device tests/EXPECTED uses.
drydock_add_test(NAME known_callers
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/known-callers.sh" "${DRYDOCK_BIN}")

# compat/insert_dylib.sh's own suite: the seventh wrapper's grammar, its five
# prompts (--all-yes and the no-tty refusal), and the divergences declared in
# compat/README.md's insert_dylib table. Deliberately NOT part of
# tests/compat-sweep.sh or tests/known-callers.sh -- see this test file's own
# header for why (no known caller to replay, and the sweep's matrix is frozen
# for the six historical tools).
drydock_macos_test(insert_dylib_test "Mach-O fixtures built with clang22 and ld64.lld, and codesign"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/insert_dylib_test.sh" "${DRYDOCK_BIN}")
# A modest ceiling, not ctest's 1500s default: this is the one test in the
# suite that opens /dev/tty through a detached (setsid'd) child expecting a
# refusal, never a read. If the setsid detachment and the /dev/tty-has-no-
# controlling-terminal assumption both broke at once, insert_dylib would
# block on a read nobody answers, and only the default timeout would
# eventually stop it -- 25 minutes of a hung CI run for what should be a
# few seconds of real work building fixtures and running the wrapper.
set_tests_properties(insert_dylib_test PROPERTIES TIMEOUT 120)

# `import redirect` and `exports`, against host-linked fixtures and bind
# streams tests/mkbindstream.c writes by hand into them.
drydock_macos_test(import_redirect_test "Mach-O fixtures built with clang22 and ld64.lld, otool and codesign_allocate"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/import_redirect_test.sh" "${DRYDOCK_BIN}")

# `import weaken` and `import flatten`, against host-linked fixtures and bind streams
# tests/mkbindstream.c writes by hand into them.
drydock_macos_test(import_weaken_test "Mach-O fixtures built with clang22 and ld64.lld, mkbindstream"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/import_weaken_test.sh" "${DRYDOCK_BIN}")

# Two adjacent segments named __DATA after a rename: bind indices as dyld reads
# them, which llvm-objdump miscounts.
drydock_macos_test(same_name_segments_test "Mach-O fixtures built with clang22 and ld64.lld, llvm-objdump"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/same_name_segments_test.sh" "${DRYDOCK_BIN}")

# jdk-25's scripts over upstream JavaFX 25.0.5.1's Mac natives, where that
# evidence is on this host; 77 elsewhere.
drydock_macos_test(jfx_natives_test "runs jdk-25's scripts over JavaFX natives kept on the maintainer's Mac"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/jfx_natives_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(jfx_natives_test PROPERTIES SKIP_RETURN_CODE 77)
set_property(TEST jfx_natives_test APPEND PROPERTY LABELS not-in-guest)

# 10.9's kxld links a kext `vnodeop wrap` rewrote against the library that exports its wrapper, loading
# nothing; the maintainer names both kexts. 77 without them, or off 10.9.
drydock_macos_test(vnodeop_wrap_kxld_test "links with 10.9's kxld through kextutil, against kexts kept on the maintainer's Mac"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/vnodeop_wrap_kxld_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(vnodeop_wrap_kxld_test PROPERTIES SKIP_RETURN_CODE 77)
set_property(TEST vnodeop_wrap_kxld_test APPEND PROPERTY LABELS not-in-guest)

# `weak-def announce`, against fixtures linked here and weak-bind streams
# tests/mkbindstream.c writes by hand into them.
drydock_macos_test(weak_def_test "Mach-O fixtures built with clang22 and ld64.lld, mkbindstream"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/weak_def_test.sh" "${DRYDOCK_BIN}")

# The same statement at run time: a C++ fixture through libcxx22 on 10.9.
drydock_macos_test(weak_def_runs_test "runs a C++ fixture through libcxx22 on 10.9"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/weak_def_runs_test.sh" "${DRYDOCK_BIN}")

# `loads`: a load graph from clang22-built fixtures and a hand-written floor table; nothing is executed.
drydock_add_test(NAME loads_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/loads_test.sh" "${DRYDOCK_BIN}")
# The floor table: verify on any host; capture on 10.9.5 13F1911, reading system dylibs and running codesign, else 77.
drydock_add_test(NAME loads_floor_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/loads_floor_test.sh" "${DRYDOCK_BIN}")
# `symbols`: each import against an exports table, from clang22-built fixtures and hand-written tables; nothing is executed.
drydock_add_test(NAME loads_symbols_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/loads_symbols_test.sh" "${DRYDOCK_BIN}")
# mld_opts: a load graph confined to its input, with the executable named or unknown, through a test-only driver.
add_executable(loads-opts-driver tests/loads-opts-driver.c)
target_compile_options(loads-opts-driver PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(loads-opts-driver PRIVATE drydockcore)
drydock_add_test(NAME loads_opts_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/loads_opts_test.sh" "${DRYDOCK_BIN}" "$<TARGET_FILE:loads-opts-driver>")
# The exports table beside the floor table: verify on any host; capture on 10.9.5 13F1911, else only the verify half runs.
drydock_add_test(NAME loads_exports_floor_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/loads_exports_floor_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(weak_def_runs_test PROPERTIES SKIP_RETURN_CODE 77)

# A lazy import moved into the bind stream as weak: 10.9's dyld binds it at launch.
drydock_macos_test(import_weaken_runs_test "runs fixtures on 10.9"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/import_weaken_runs_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(import_weaken_runs_test PROPERTIES SKIP_RETURN_CODE 77)

# `symbol rename` on objects built here, linked with ld64.lld and run;
# the object gate's refusals.
drydock_macos_test(uuid_stamp_test "x86_64 Mach-O fixtures linked with clang22 and ld64.lld"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/uuid_stamp_test.sh" "${DRYDOCK_BIN}")

drydock_macos_test(symbol_rename_test "objects built with clang22, linked by ld64.lld and run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/symbol_rename_test.sh" "${DRYDOCK_BIN}")

# platform: host-agnostic -- kexts from tests/mkkext.c; `vnodeop replace` and its gate.
drydock_add_test(NAME vnodeop_replace_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/vnodeop_replace_test.sh" "${DRYDOCK_BIN}")
# platform: host-agnostic -- kexts from tests/mkkext.c; `vnodeop wrap` through the CLI.
drydock_add_test(NAME vnodeop_wrap_cli_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/vnodeop_wrap_cli_test.sh" "${DRYDOCK_BIN}")

# `symbol rename` across archives made by clang22's llvm-libtool-darwin, llvm-ar and llvm-ranlib:
# linked and run, the rebuilt index compared with ranlib's.
drydock_macos_test(archive_rename_test "archives made by clang22's llvm-libtool-darwin, llvm-ar and llvm-ranlib, linked by ld64.lld and run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/archive_rename_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(archive_rename_test PROPERTIES SKIP_RETURN_CODE 77)
drydock_macos_test(legacysupport_rename_test "MacPorts' libMacportsLegacySupport.a, linked by ld64.lld and run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/legacysupport_rename_test.sh" "${DRYDOCK_BIN}")
set_tests_properties(legacysupport_rename_test PROPERTIES SKIP_RETURN_CODE 77)
drydock_add_test(NAME macfuse_golden_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/macfuse_golden_test.sh" "${DRYDOCK_BIN}")
drydock_add_test(NAME equivalence_compare_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/equivalence_compare_test.sh")
# platform: host-agnostic -- hand-made test lists; the equivalence job compares macOS's and Linux's real ones.
drydock_add_test(NAME macos_only_list_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/macos_only_list_test.sh")
# platform: host-agnostic -- stub tools; a crash in produce is named as a signal, a findings exit kept as an output.
drydock_add_test(NAME equivalence_produce_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/equivalence_produce_test.sh")
# platform: host-agnostic -- a hand-made CTestCostData.txt and a stub ctest.
drydock_add_test(NAME slow_label_hint_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/slow_label_hint_test.sh")
# platform: host-agnostic -- files the test writes, fetched by file:// URL.
drydock_add_test(NAME pinned_input_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/pinned_input_test.sh")
# platform: host-agnostic -- a hand-made staged tree; the reference tests' inputs hash and stamps.
drydock_add_test(NAME reference_inputs_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference_inputs_test.sh")
# platform: host-agnostic -- reads the committed Xcode project fixtures and lays their skeletons out in a temp dir.
drydock_add_test(NAME xcode_goldens_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode_goldens_test.sh")
# platform: host-agnostic -- scripts/xcode-goldens.sh --settings with its tool hooks naming a fake Xcode made in the
# test; python3 and perl are the host's. Kept out of the 10.9 guest, which has no python3.
drydock_add_test(NAME xcode_goldens_capture_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh" sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode_goldens_capture_test.sh")
set_property(TEST xcode_goldens_capture_test APPEND PROPERTY LABELS not-in-guest)
# platform: host-agnostic -- drydock-xcode plist-dump on the committed Xcode fixtures and hand-written plists.
drydock_add_test(NAME xcode_plist COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/plist_test.sh")
set_tests_properties(xcode_plist PROPERTIES TIMEOUT 60 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode inputs on the committed Xcode fixtures, laid out as their skeletons.
drydock_add_test(NAME xcode_inputs COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/inputs_test.sh")
set_tests_properties(xcode_inputs PROPERTIES TIMEOUT 120 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode export on the committed Xcode fixtures, laid out as their skeletons.
drydock_add_test(NAME xcode_export COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/export_test.sh")
set_tests_properties(xcode_export PROPERTIES TIMEOUT 120 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode xcconfig-dump on the committed settings fixtures and on files generated here.
drydock_add_test(NAME xcode_xcconfig COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/xcconfig_test.sh")
set_tests_properties(xcode_xcconfig PROPERTIES TIMEOUT 120 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode settings on the committed settings fixtures and on projects generated here.
drydock_add_test(NAME xcode_settings COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/settings_test.sh")
set_tests_properties(xcode_settings PROPERTIES TIMEOUT 600 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode settings with Xcode's defaults on the committed settings fixtures and on
# projects generated here, and scripts/xcode-defaults.sh on the committed goldens.
drydock_add_test(NAME xcode_defaults COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/defaults_test.sh")
set_tests_properties(xcode_defaults PROPERTIES TIMEOUT 300 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode flags and classify on the committed settings fixtures Xcode built and on
# projects generated from them here.
drydock_add_test(NAME xcode_flags COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/flags_test.sh")
set_tests_properties(xcode_flags PROPERTIES TIMEOUT 300 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode hmap and hmap-dump on the committed settings fixtures Xcode built, on
# projects generated from them here and on header maps made here.
drydock_add_test(NAME xcode_hmap COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/hmap_test.sh")
set_tests_properties(xcode_hmap PROPERTIES TIMEOUT 300 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode describe, with inputs, settings and flags, on the committed settings
# fixtures, the real projects laid out as their skeletons, mulle fixtures and projects generated here.
drydock_add_test(NAME xcode_describe COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/describe_test.sh")
set_tests_properties(xcode_describe PROPERTIES TIMEOUT 600 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
# platform: host-agnostic -- drydock-xcode settings and describe on the three real projects laid out as their skeletons,
# against iterm2's hand-copied tables, and flags and describe on settings fixtures copied here.
drydock_add_test(NAME xcode_iterm2_tables COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
  sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/iterm2_tables_test.sh")
set_tests_properties(xcode_iterm2_tables PROPERTIES TIMEOUT 300 ENVIRONMENT "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE}")
if(APPLE)
  # platform: Apple only -- guard malloc, where ASan is absent (10.9), under truncated and malformed plists.
  drydock_add_test(NAME xcode_plist_gmalloc COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
    sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/plist_test.sh")
  set_property(TEST xcode_plist_gmalloc APPEND PROPERTY LABELS macos-only)
  set_tests_properties(xcode_plist_gmalloc PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 ENVIRONMENT
    "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE};DRYDOCK_XCODE_GMALLOC=1")
  foreach(cmd inputs export xcconfig settings defaults flags hmap describe iterm2_tables)
    drydock_add_test(NAME xcode_${cmd}_gmalloc COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lib/leaves-no-tmp.sh"
      sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/xcode/${cmd}_test.sh")
    set_property(TEST xcode_${cmd}_gmalloc APPEND PROPERTY LABELS macos-only)
    set_tests_properties(xcode_${cmd}_gmalloc PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 ENVIRONMENT
      "DRYDOCK_XCODE=${DRYDOCK_XCODE_EXE};DRYDOCK_XCODE_GMALLOC=1")
  endforeach()
endif()
# platform: host-agnostic -- stub commands under tests/lib/leaves-no-tmp.sh.
drydock_add_test(NAME leaves_no_tmp_test COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/leaves_no_tmp_test.sh")
drydock_add_test(NAME installed_bin_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/installed_bin_test.sh" "${DRYDOCK_BIN}")

# compat/bake-mavericks-shim.sh end to end, including a baked binary that runs
# with the shim's implementation and no DYLD_* variables.
drydock_macos_test(bake_mavericks_shim_test "Mach-O programs built with clang22 and ld64.lld, codesign, and running them"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/bake_mavericks_shim_test.sh" "${DRYDOCK_BIN}")

# A grown binary, run beside its input with the same arguments and
# environment: stdout, stderr and exit status must agree.
drydock_macos_test(grown_binary_runs_test "Mach-O programs built with clang22 and ld64.lld, then run"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/grown_binary_runs_test.sh" "${DRYDOCK_BIN}")

# Regression coverage for two heap-overflow crashes a code review found in
# add_version_min and retag_swift_classes after they were converted onto
# src/image.h -- mi_open validates load commands, not section file ranges or
# addresses derived from them, so a fixture can pass mi_open cleanly and
# still contain an out-of-bounds reference. See the script's own header for
# what each fixture is shaped to trigger.
drydock_macos_test(leaf_tool_crashes "Mach-O fixtures built with clang22"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/leaf-tool-crashes.sh" "${DRYDOCK_BIN}")

# src/live.h -- the header-only, malloc-free query surface for
# avxemu (docs/PROPOSAL.md's "Shape": "live.h is deliberately a header, not
# part of the library"). Deliberately NOT linked against drydockcore: live.h
# is standalone by design (see its own top comment), and this test proves
# that by needing nothing but -I src. Queries run against this test binary's
# OWN loaded image via _dyld_get_image_header/_dyld_get_image_vmaddr_slide,
# same reasoning as image_test reading a real linker-built fixture instead
# of a synthetic one. WORKING_DIRECTORY is the source dir because the test
# shells out to `cc -c tests/live_probe.c` and `nm` on the result to prove
# a TU that includes only live.h stays free of malloc/free/stdio -- the
# constraint pin `tests/README.md` calls for, wired
# into CI rather than left as an unchecked comment.
if(APPLE)
  add_executable(live_test tests/live_test.c)
  target_compile_options(live_test PRIVATE -O2 -Wall -Wextra)
  target_include_directories(live_test PRIVATE src)
endif()
drydock_macos_test(live_test "dyld's own loaded image"
  COMMAND sh -c "ROOT=\"\$0\"; . \"\$ROOT/tests/lib/toolchain.sh\" && exec \"\$1\"" "${CMAKE_CURRENT_SOURCE_DIR}"
          "$<TARGET_FILE:live_test>"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

if(TARGET tool_dir)
  add_dependencies(tool_dir ${DRYDOCK_TOOL_HELPERS})
endif()
get_property(handed GLOBAL PROPERTY DRYDOCK_BIN_TESTS)
list(APPEND handed tool_dir_test)
list(JOIN handed " " handed)
drydock_add_test(NAME tool_dir_test
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/tool_dir_test.sh" "${DRYDOCK_BIN}"
          "$<TARGET_FILE_DIR:drydock-macho-rewrite>" "${DRYDOCK_TOOL_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/CTestTestfile.cmake" "${handed}")

if(NOT APPLE)
  get_property(drydock_tests DIRECTORY PROPERTY TESTS)
  foreach(t IN LISTS drydock_tests)
    get_test_property(${t} ENVIRONMENT env)
    if(env MATCHES "MallocScribble=1")
      set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT MALLOC_PERTURB_=85)
    endif()
  endforeach()
endif()

# Last, so no test's own ENVIRONMENT replaces it.
get_property(drydock_all_tests DIRECTORY PROPERTY TESTS)
foreach(t IN LISTS drydock_all_tests)
  set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "CLANG22=${DRYDOCK_CLANG22}")
endforeach()

# Over two minutes on a quiet 10.9 host (CTestCostData, 2026-12-08); the x86_64-quick preset leaves them out, and
# scripts/slow-label-hint.sh names any other test that grows past that. Every host registers all of them, so a
# misspelled or renamed one stops the configure.
foreach(t objc_reference_rebuild objc_compare objc_provider objc_classification objc_reference_set raise_corpus_test
          hdrref_table_rule_test objc_inline objc_closure objc_guard_evidence objc_attest objc_reader objc_regexec
          objc_source_hash objc_tail)
  set_property(TEST ${t} APPEND PROPERTY LABELS slow)
endforeach()
