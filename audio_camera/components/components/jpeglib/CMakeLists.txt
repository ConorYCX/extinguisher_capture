# file(GLOB source_file ./*.c) #意味着 source_file 代表了当前路径下的所有.c文件
idf_component_register(SRCS "${source_file}"  #设置源文件
                    INCLUDE_DIRS .) #设置头文件