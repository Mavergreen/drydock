# No -std=: src/declassify.c (patch_macho's conversion) assigns to an anonymous struct, which clang rejects under -std=c11 and accepts
# in its default gnu dialect. Verified across all six.
set(CMAKE_C_STANDARD_REQUIRED OFF)

# The toolkit library the seven rewriters were converged onto (docs/PROPOSAL.md
# "Shape").
#
# Target name is drydockcore, not drydock-macho-rewrite, so it does not collide with
# the `drydock-macho-rewrite` CLI executable's target. It is deliberately NOT linked
# into every tool: only what actually includes a header from src/ links it, so
# a tool that gains a dependency does so visibly, in this file.
add_library(drydock_bzip2 STATIC
  vendor/bzip2/blocksort.c vendor/bzip2/bzlib.c vendor/bzip2/compress.c
  vendor/bzip2/crctable.c vendor/bzip2/decompress.c vendor/bzip2/huffman.c
  vendor/bzip2/randtable.c)
target_include_directories(drydock_bzip2 PUBLIC vendor/bzip2)
target_compile_definitions(drydock_bzip2 PRIVATE BZ_NO_STDIO)
target_compile_options(drydock_bzip2 PRIVATE -O2 -w)

add_library(drydockcore STATIC src/uleb.c src/image.c src/ordinals.c src/fat.c src/trie.c src/lc_kinds.c src/atomic_write.c src/linkedit.c src/grow.c src/rewrite.c src/version_min.c src/segname.c src/swift_retag.c src/declassify.c src/script.c src/edit.c src/arch_names.c src/relations.c src/imports.c src/redirect.c src/exports.c src/objc_meth.c src/hdrref.c src/x86len.c src/rebase.c src/objc_abs.c src/linkedit_order.c src/linkedit_pack.c src/respell.c src/symrename.c src/vnodeop.c src/vnodeop_wrap.c src/archive.c src/uuid.c src/binddata.c src/weakdef.c src/loads.c src/weaken.c src/gz.c src/codesig.c src/walk.c src/walk_zip.c src/walk_asar.c src/walk_links.c src/sha256hex.c src/macho_walk.c src/patch_manifest.c src/patch_delta.c src/patch_engine.c vendor/puff/puff.c vendor/utf8proc/utf8proc.c)
# Put the plist readers in separate archive members. Tools that already
# link those readers as objects do not extract them a second time.
set(DRYDOCK_ENTITLEMENT_READERS src/verdict/xmlplist.c src/resources/asciiplist.c src/resources/bplist.c)
target_sources(drydockcore PRIVATE src/entitlement_report.c ${DRYDOCK_ENTITLEMENT_READERS})
set_source_files_properties(src/entitlement_report.c PROPERTIES COMPILE_OPTIONS "-Wextra;-Werror")
# The version `uuid set stamped` writes into bytes 2 and 3 of the UUID (src/uuid.h).
target_compile_definitions(drydockcore PRIVATE
  DRYDOCK_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} DRYDOCK_VERSION_MINOR=${PROJECT_VERSION_MINOR})
target_link_libraries(drydockcore PRIVATE drydock_bzip2)
target_include_directories(drydockcore PUBLIC src)
target_include_directories(drydockcore PUBLIC vendor/bzip2 vendor/puff vendor/utf8proc)
target_compile_options(drydockcore PRIVATE -O2 -Wall)
target_sources(drydockcore PRIVATE src/patch_provenance.c)
set_source_files_properties(src/walk.c src/walk_zip.c src/walk_asar.c src/walk_links.c src/macho_walk.c src/patch_manifest.c src/patch_delta.c src/patch_engine.c src/patch_provenance.c PROPERTIES COMPILE_OPTIONS "-Wextra;-Werror")

# ALL SIX historical tools are now /bin/sh WRAPPERS around drydock-macho-rewrite. Each keeps its original installed name, because
# mavericksforever.com/claude/install.sh fetches patch_macho, change_dylib and
# add_version_min BY THOSE NAMES -- the wrappers are drop-in, as
# compat/README.md's 'What "drop-in" means here, precisely' defines it.
#
# fix_macho was the holdout: it could not be wrapped while a wrapper had to
# PRESERVE its behaviour, because `drydock-macho-rewrite dylib` rewrites a longer path using
# header pad where fix_macho refused outright, and a chained -rename_seg
# chains where fix_macho's single pass did not. The repo owner ruled those --
# and three more -- improvements to ADOPT deliberately, which is what made
# this possible; compat/README.md's "fix_macho: the adopted divergences" table
# states all five with their reasons and the test holding each.
#
# So drydock-macho-rewrite is now the ONLY Mach-O rewriting binary this repo builds or
# installs, and compat/ contains no C at all. MACHO_TOOLS is deliberately
# still here, empty: it is the list a future compiled compat tool would join,
# and its emptiness is the measurable form of "the goal is met".
#
# insert_dylib and bake-mavericks-shim are the two names below that are not
# among the six: each wraps a grammar this repo never shipped
# (Wowfunhappy/insert_dylib, and Wowfunhappy's bake-mavericks-shim.py), staged
# the same way for the same reason -- convenience, not compatibility debt.
# Each wrapper's own header says more.
set(MACHO_WRAPPERS
  patch_macho
  change_dylib
  add_version_min
  rename_segment
  retag_swift_classes
  fix_macho
  insert_dylib
  bake-mavericks-shim)

set(MACHO_TOOLS)

foreach(tool IN LISTS MACHO_TOOLS)
  add_executable(${tool} compat/${tool}.c)
  target_compile_options(${tool} PRIVATE -O2 -Wall)
  target_link_libraries(${tool} PRIVATE drydockcore)
  # The compat guard is the in-CI equivalence proof: no 10.9 runner validates
  # these, so the build fails if a binary declares a floor above its arch's pin
  # (10.9 for x86_64) or links a symbol 10.9 lacks. It matters more here than in most of the family, because
  # these tools are themselves what makes other binaries loadable on 10.9.
  if(DRYDOCK_STANDALONE STREQUAL "")
    mavericks_assert_binary_compatible(${tool})
  endif()
endforeach()

# The CLI: everything it does delegates in-process to drydockcore. The
# rewrites once ran as SUBPROCESSES (change_dylib / add_version_min next to
# drydock-macho-rewrite), which made drydock-macho-rewrite depend at runtime on the very binaries
# it is meant to replace; now the callers share the code instead. Kept
# out of the ${tool}.c-named foreach above because its source lives in cli/. No
# root include path is needed: every header it includes now lives in src/,
# reached via drydockcore's PUBLIC src include (below), same as every other tool.
add_executable(drydock-macho-rewrite cli/drydock-macho-rewrite.c)
target_compile_options(drydock-macho-rewrite PRIVATE -O2 -Wall)
target_link_libraries(drydock-macho-rewrite PRIVATE drydockcore)
if(APPLE AND DRYDOCK_STANDALONE STREQUAL "")
  mavericks_assert_binary_compatible(drydock-macho-rewrite)
endif()

# Stage the wrappers and the two files they source NEXT TO drydock-macho-rewrite in the build
# tree, under their installed names, so ctest exercises exactly the layout
# that ships -- a wrapper looks for drydock-macho-rewrite, drydock-macho-rewrite-compat.sh and
# drydock-macho-rewrite-translate.sh in its own directory. $<TARGET_FILE_DIR:drydock-macho-rewrite> rather
# than CMAKE_CURRENT_BINARY_DIR so this holds for a multi-config generator
# too, and a plain ALL target rather than OUTPUT rules because a generator
# expression in an OUTPUT needs CMake 3.20 and this project asks for 3.16.
# copy_if_different keeps the per-build cost to eight stat calls (six
# wrappers plus the two files they source).
#
# translate.sh is the one file renamed on the way out: a bin directory full of
# tools should not gain a file called `translate.sh`. Nothing else about it
# changes, and compat/drydock-macho-rewrite-compat.sh is what knows the installed name.
add_custom_target(compat_wrappers ALL
  COMMENT "staging the compat wrappers next to drydock-macho-rewrite")
add_dependencies(compat_wrappers drydock-macho-rewrite)
foreach(tool IN LISTS MACHO_WRAPPERS)
  add_custom_command(TARGET compat_wrappers POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/compat/${tool}.sh"
            "$<TARGET_FILE_DIR:drydock-macho-rewrite>/${tool}")
endforeach()
add_custom_command(TARGET compat_wrappers POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/compat/drydock-macho-rewrite-compat.sh"
          "$<TARGET_FILE_DIR:drydock-macho-rewrite>/drydock-macho-rewrite-compat.sh")
add_custom_command(TARGET compat_wrappers POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/compat/translate.sh"
          "$<TARGET_FILE_DIR:drydock-macho-rewrite>/drydock-macho-rewrite-translate.sh")

# Stage the manual pages in the build tree alongside the built commands'
# documentation, matching the installed share/man/man1 location.
set(DRYDOCK_MANPAGES drydock-macho-rewrite.1)
if(DRYDOCK_STANDALONE STREQUAL "")
  list(APPEND DRYDOCK_MANPAGES drydock-codesign.1 drydock-objc.1 drydock-patch.1 drydock-resources.1 drydock-verdict.1 drydock-xcode.1)
endif()
set(DRYDOCK_MANPAGE_DIR "$<TARGET_FILE_DIR:drydock-macho-rewrite>/man1")
set(DRYDOCK_MANPAGE_SOURCES)
foreach(page IN LISTS DRYDOCK_MANPAGES)
  list(APPEND DRYDOCK_MANPAGE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/man/${page}")
endforeach()
add_custom_target(manpage ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory "${DRYDOCK_MANPAGE_DIR}"
  DEPENDS drydock-macho-rewrite ${DRYDOCK_MANPAGE_SOURCES}
  COMMENT "staging the manual pages")
foreach(page IN LISTS DRYDOCK_MANPAGES)
  add_custom_command(TARGET manpage POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/man/${page}" "${DRYDOCK_MANPAGE_DIR}/${page}")
endforeach()

# ${MACHO_TOOLS} is empty now that fix_macho is a wrapper, so this installs
# drydock-macho-rewrite and nothing else. It is left expanded rather than deleted for the
# same reason the empty list above is: a future compiled compat tool joins
# that list and needs no change here.
install(TARGETS ${MACHO_TOOLS} drydock-macho-rewrite RUNTIME DESTINATION bin)

# The wrappers install under the historical binaries' exact names, into the
# same directory as drydock-macho-rewrite -- that co-location is how each one finds drydock-macho-rewrite
# and its two support files at run time.
foreach(tool IN LISTS MACHO_WRAPPERS)
  install(PROGRAMS "compat/${tool}.sh" DESTINATION bin RENAME "${tool}")
endforeach()
install(PROGRAMS "compat/drydock-macho-rewrite-compat.sh" DESTINATION bin)
install(PROGRAMS "compat/translate.sh" DESTINATION bin RENAME drydock-macho-rewrite-translate.sh)
install(FILES ${DRYDOCK_MANPAGE_SOURCES} DESTINATION share/man/man1)
# spec: drydock-macho-rewrite loads finds its floor table at realpath(binary)/../../share/drydock/loads/reference/floor.tsv.
install(DIRECTORY "reference/loads/" DESTINATION share/drydock/loads/reference)
