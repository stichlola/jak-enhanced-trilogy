add_subdirectory(level_tools)

add_executable(dgo_unpacker
        dgo_unpacker.cpp)
target_link_libraries(dgo_unpacker common)

add_executable(dgo_packer
        dgo_packer.cpp)
target_link_libraries(dgo_packer common)

add_executable(memory_dump_tool
        memory_dump_tool/main.cpp)
target_link_libraries(memory_dump_tool common decomp)

add_executable(type_searcher
        type_searcher/main.cpp)
target_link_libraries(type_searcher common decomp)

add_executable(formatter
        formatter/main.cpp)
target_link_libraries(formatter common tree-sitter)

# Jak Enhanced: what the wind moves in each level's .fr3
add_executable(wind_list
        enhanced/wind_list.cpp
        ../game/graphics/opengl_renderer/loader/EnhancedTieWind.cpp)
target_link_libraries(wind_list common)

# Jak Enhanced: the moving models of a level (names, sizes, .obj)
add_executable(merc_dump enhanced/merc_dump.cpp)
target_link_libraries(merc_dump common)
