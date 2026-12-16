# Strict warning policy for OUR components only (never include this from vendored/third-party code).
# Usage (after idf_component_register): ld_strict_warnings()
function(ld_strict_warnings)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
endfunction()
