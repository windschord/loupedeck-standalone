# Berry scripting language (git submodule: components/berry/berry, pinned to upstream master 9f6fbc9, 2026-11-11).
# Why not the v1.1.0 tag: its json.load overflows the Berry stack on nested input (heap-buffer-overflow in be_pushvalue);
# the fix (be_stack_require in be_jsonlib.c, upstream 649808f) is only on master, there is no tag after v1.1.0 yet.
#
# Berry needs generated constant tables (be_const_strtab*.h, be_fixed_*.h) produced by tools/coc.
# We generate them AT BUILD TIME so no generated code is committed and the pinned submodule stays
# pristine:
#   1. copy berry/src/* into <build>/berry/src          (upstream sources #include "../generate/...")
#   2. run  python tools/coc/coc -o <build>/berry/generate <build>/berry/src -c port/berry_conf.h
#   3. compile the copied sources
# The custom command re-runs whenever a Berry source, berry_conf.h or coc itself changes.
# coc is pure-stdlib Python 3 and uses the IDF python (${PYTHON}).
# Our own native modules (ld, net) are plain bntvmodule tables in components/script and are
# therefore not scanned by coc.

set(BERRY_UPSTREAM  ${CMAKE_CURRENT_LIST_DIR}/berry)
set(BERRY_CONF_DIR  ${CMAKE_CURRENT_LIST_DIR}/port)
set(BERRY_GEN_ROOT  ${CMAKE_CURRENT_BINARY_DIR}/berry)

if(CMAKE_BUILD_EARLY_EXPANSION)
    # requirements scan (script mode): no custom commands allowed here
    idf_component_register(INCLUDE_DIRS ${BERRY_CONF_DIR} ${BERRY_GEN_ROOT}/src)
    return()
endif()

if(NOT EXISTS ${BERRY_UPSTREAM}/src/berry.h)
    message(FATAL_ERROR
        "Berry submodule missing. Run: git submodule update --init --recursive "
        "(components/berry/berry)")
endif()

file(GLOB BERRY_SRC_FILES ${BERRY_UPSTREAM}/src/*.c ${BERRY_UPSTREAM}/src/*.h)
file(GLOB COC_FILES ${BERRY_UPSTREAM}/tools/coc/*.py ${BERRY_UPSTREAM}/tools/coc/coc)

set(BERRY_C_FILES "")
set(BERRY_COPIED  "")
foreach(f ${BERRY_SRC_FILES})
    get_filename_component(n ${f} NAME)
    list(APPEND BERRY_COPIED ${BERRY_GEN_ROOT}/src/${n})
    if(n MATCHES "\\.c$")
        list(APPEND BERRY_C_FILES ${BERRY_GEN_ROOT}/src/${n})
    endif()
endforeach()

add_custom_command(
    OUTPUT ${BERRY_COPIED} ${BERRY_GEN_ROOT}/generate/be_const_strtab.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BERRY_GEN_ROOT}/generate
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${BERRY_UPSTREAM}/src ${BERRY_GEN_ROOT}/src
    COMMAND ${PYTHON} ${BERRY_UPSTREAM}/tools/coc/coc -o ${BERRY_GEN_ROOT}/generate
            ${BERRY_GEN_ROOT}/src -c ${BERRY_CONF_DIR}/berry_conf.h
    DEPENDS ${BERRY_SRC_FILES} ${COC_FILES} ${BERRY_CONF_DIR}/berry_conf.h
    COMMENT "Berry: generating constant tables with coc"
    VERBATIM)

file(MAKE_DIRECTORY ${BERRY_GEN_ROOT}/src ${BERRY_GEN_ROOT}/generate)
idf_component_register(SRCS ${BERRY_C_FILES}
                       INCLUDE_DIRS ${BERRY_CONF_DIR} ${BERRY_GEN_ROOT}/src)

# Third-party code: do not let our -Werror/-Wextra policy apply to upstream sources.
target_compile_options(${COMPONENT_LIB} PRIVATE -w)
# be_modtab.c / be_port.c (module table, stdout, file stubs) live in components/script.
