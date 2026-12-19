include("${CMAKE_CURRENT_LIST_DIR}/abi.cmake")
list(JOIN cedar_abi "\n" manifest)
set(abi_file "${CMAKE_CURRENT_BINARY_DIR}/cedarmac-abi.txt")
file(GENERATE OUTPUT "${abi_file}" CONTENT "${manifest}\n")

idf_build_get_property(python PYTHON)
set(archives "")
foreach(name IN ITEMS cedarmac cedarmac_hw cedarmac_wpa cedarmac_ecc)
    idf_component_get_property(lib ${name} COMPONENT_LIB)
    list(APPEND archives "$<TARGET_FILE:${lib}>")
endforeach()
add_custom_target(cedarmac_package
    COMMAND "${python}" "${CMAKE_CURRENT_LIST_DIR}/../tools/package_idf.py"
            --ar "${CMAKE_AR}" --strip "${CMAKE_STRIP}" --abi "${abi_file}"
            --output "${CMAKE_BINARY_DIR}/cedarmac-package" ${archives}
    DEPENDS ${archives}
    COMMENT "Packaging the ESP32 Wi-Fi driver and public headers"
    VERBATIM)
