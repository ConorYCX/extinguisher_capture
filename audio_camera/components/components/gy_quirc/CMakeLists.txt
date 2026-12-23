idf_component_register(  SRCS decode.c
                            identify.c
                            esp_quirc.c
                            version_db.c
                            
                            convert.c
                            demoutil.c
                            dthash.c
                            mjpeg.c
                            scanner.c

                         INCLUDE_DIRS "./include"
                         REQUIRES "jpeglib"
                       )

# Perfomance optimization; see quirc README.md for an explanation of these options
target_compile_definitions(${COMPONENT_LIB} PRIVATE QUIRC_FLOAT_TYPE=float)
target_compile_definitions(${COMPONENT_LIB} PRIVATE QUIRC_USE_TGMATH)
