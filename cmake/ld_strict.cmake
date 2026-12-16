# Strict warning policy for OUR components only (never include this from vendored/third-party code).
# Usage (after idf_component_register): ld_strict_warnings()
#
# ESP-IDF's default compile options contain -Wno-error=deprecated-declarations,
# -Wno-error=unused-function, -Wno-error=unused-variable and -Wno-error=unused-but-set-variable,
# which a plain trailing -Werror does NOT override (the specific -Wno-error=X wins for X).
# The explicit -Werror=X flags below re-enable them; they must come after the IDF flags
# (verified on the real command line in build/compile_commands.json, see docs/TESTING.md).
function(ld_strict_warnings)
    target_compile_options(${COMPONENT_LIB} PRIVATE
        -Wall -Wextra -Werror
        -Werror=deprecated-declarations
        -Werror=unused-function
        -Werror=unused-variable
        -Werror=unused-but-set-variable)
endfunction()
