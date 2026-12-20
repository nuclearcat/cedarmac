# esp-idf creates the ELF target in the project directory after registering
# components. Attach to it there, once lwIP and the linker map are available.
function(cedarmac_finish_project)
    if(CONFIG_CEDARMAC_ARP_QUEUE_LEN GREATER 3)
        idf_component_get_property(lwip_target lwip COMPONENT_LIB)
        target_compile_definitions(${lwip_target} PUBLIC ARP_QUEUE_LEN=${CONFIG_CEDARMAC_ARP_QUEUE_LEN})
    endif()

    # The bundled examples already check each role's required symbols.
    if(CONFIG_CEDARMAC_EXAMPLES)
        return()
    endif()
    idf_build_get_property(firmware EXECUTABLE)
    if(NOT firmware)
        return()
    endif()
    set(verify "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/verify_wifi.cmake")
    set_property(TARGET ${firmware} APPEND PROPERTY LINK_DEPENDS "${verify}")
    add_custom_command(TARGET ${firmware} POST_BUILD
                       COMMAND "${CMAKE_COMMAND}" "-DMAP=${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.map"
                               -DCONSUMER=ON "-DSTA_ONLY=${CONFIG_CEDARMAC_STA_ONLY}"
                               "-DNO_FT=${CONFIG_CEDARMAC_STA_NO_FT}"
                               "-DNO_SAE=${CONFIG_CEDARMAC_STA_NO_SAE}" -P "${verify}"
                       VERBATIM)
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL cedarmac_finish_project)
