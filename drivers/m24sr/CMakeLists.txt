add_library(m24sr STATIC m24sr.c)
target_include_directories(m24sr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../include)
target_link_libraries(app PRIVATE m24sr)