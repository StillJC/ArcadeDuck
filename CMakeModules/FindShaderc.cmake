# Finds a stock shaderc install, which ships no CMake package.
#  Shaderc_FOUND - shaderc was found
#  Shaderc::shaderc_shared - imported target for the shared library

find_path(SHADERC_INCLUDE_DIR shaderc/shaderc.h)
find_library(SHADERC_LIBRARY NAMES shaderc_shared)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Shaderc DEFAULT_MSG SHADERC_LIBRARY SHADERC_INCLUDE_DIR)

if(Shaderc_FOUND AND NOT TARGET Shaderc::shaderc_shared)
  add_library(Shaderc::shaderc_shared SHARED IMPORTED)
  set_target_properties(Shaderc::shaderc_shared PROPERTIES
    IMPORTED_LOCATION "${SHADERC_LIBRARY}"
    IMPORTED_LOCATION_RELEASE "${SHADERC_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${SHADERC_INCLUDE_DIR}"
    INTERFACE_COMPILE_DEFINITIONS "SHADERC_SHAREDLIB"
  )
endif()

mark_as_advanced(SHADERC_INCLUDE_DIR SHADERC_LIBRARY)
