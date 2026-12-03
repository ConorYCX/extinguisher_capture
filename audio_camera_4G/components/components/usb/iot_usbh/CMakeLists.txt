# idf_component_register(SRC_DIRS "."
#                        INCLUDE_DIRS "include"
#                        PRIV_INCLUDE_DIRS "${IDF_PATH}/components/usb/private_include"
#                        REQUIRES usb)


idf_component_register(SRC_DIRS "."
INCLUDE_DIRS "include"
PRIV_INCLUDE_DIRS "${IDF_PATH}/components/usb/private_include"
REQUIRES usb)

set(LIBS libiot_usbh)
add_library(${LIBS} STATIC IMPORTED)
set_property(TARGET ${LIBS} PROPERTY IMPORTED_LOCATION ${CMAKE_CURRENT_SOURCE_DIR}/${LIBS}.a)
target_link_libraries(${COMPONENT_LIB} INTERFACE ${LIBS})
set_property(TARGET ${LIBS} APPEND PROPERTY INTERFACE_LINK_LIBRARIES ${COMPONENT_LIB})

