
# OUR SOURCES
set(xcb_sources
xkb.c
shape.c
randr.c
)

source_group("Source Files" FILES ${xcb_sources})

add_library(libxcb STATIC ${xcb_sources} )

if(SOUI_ENABLE_CORE_LIB)
    set(SWINX_DEP_LIBS libxcb ${SWINX_DEP_LIBS}  CACHE INTERNAL "swinx_dep_libs")
endif()
target_include_directories(libxcb PRIVATE .)
target_include_directories(libxcb PRIVATE ..)
target_include_directories(libxcb PRIVATE ../xcb)
target_include_directories(libxcb PRIVATE ../sysinclude)
set_target_properties(libxcb PROPERTIES POSITION_INDEPENDENT_CODE ON)

install(TARGETS libxcb
    RUNTIME DESTINATION bin/$<CONFIG>
    LIBRARY DESTINATION lib/$<CONFIG>
    ARCHIVE DESTINATION lib/$<CONFIG>
)

set_target_properties (libxcb PROPERTIES
    FOLDER swinx
)

