# SPDX-License-Identifier: GPL-2.0-or-later
if(NOT CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    return()
endif()

set(uml_native_configs ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
list(REMOVE_DUPLICATES uml_native_configs)
set(uml_native_flags)
foreach(config IN LISTS uml_native_configs)
    string(TOUPPER "${config}" config_name)
    list(APPEND uml_native_flags CMAKE_C_FLAGS_${config_name} CMAKE_CXX_FLAGS_${config_name}
        CMAKE_ASM_FLAGS_${config_name})
endforeach()
if(NOT uml_native_flags)
    set(uml_native_flags CMAKE_C_FLAGS CMAKE_CXX_FLAGS CMAKE_ASM_FLAGS)
endif()

foreach(flags IN LISTS uml_native_flags)
    # Change optimization independently of debug info and assertion flags.
    while("${${flags}}" MATCHES "(^|[ \t])-O[01gsz]?([ \t]|$)")
        string(REGEX REPLACE "(^|[ \t])-O[01gsz]?([ \t]|$)" " " ${flags} "${${flags}}")
    endwhile()
    if(NOT flags MATCHES "^CMAKE_ASM_FLAGS" AND
            NOT "${${flags}}" MATCHES "(^|[ \t])-O(2|3|fast)([ \t]|$)")
        string(APPEND ${flags} " -O2")
    endif()
endforeach()
