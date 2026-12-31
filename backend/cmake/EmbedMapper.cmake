# Keep connection-bound statements available even during schema bootstrap,
# before the application mapper registry or deployment directory exists.
function(cnetboot_embed_mapper target input)
    get_filename_component(path "${input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    get_filename_component(name "${path}" NAME)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    set_property(GLOBAL APPEND PROPERTY CNETBOOT_EMBEDDED_MAPPERS "${path}")
    file(READ "${path}" body)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/embedded/${name}.inc"
        CONTENT "R\"cnetboot(${body})cnetboot\"" @ONLY)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/embedded")
endfunction()
