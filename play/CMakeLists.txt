add_executable(gangho-party party.cpp)
target_link_libraries(gangho-party PRIVATE mudlet_headless mudlet_lsan_hooks)
target_link_options(gangho-party PRIVATE "LINKER:--disable-new-dtags")
set_target_properties(gangho-party PROPERTIES ENABLE_EXPORTS ON)
