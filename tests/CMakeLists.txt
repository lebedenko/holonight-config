add_executable(holonight_config_tests
    test_input.cpp
    test_shortcuts.cpp
    test_pointer.cpp
    test_main.cpp
    test_assertions.cpp
    test_appearance.cpp
    test_codec.cpp
    test_document.cpp
    test_document_storage_faults.cpp
    test_path.cpp
    test_store.cpp
)
target_link_options(holonight_config_tests PRIVATE -Wl,--export-dynamic)
target_link_libraries(holonight_config_tests PRIVATE HoloNight::ConfigTestSupport)
target_compile_features(holonight_config_tests PRIVATE cxx_std_20)
add_test(NAME holonight_config_tests COMMAND holonight_config_tests)

configure_file(consumer_test.cmake.in consumer_test.cmake @ONLY)
add_test(NAME holonight_config_consumer_test
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_BINARY_DIR}/consumer_test.cmake)

# Keep the installed-package probe covered by compile commands and static analysis.
# Its isolated install/run acceptance remains in holonight_config_consumer_test.
add_library(holonight_config_consumer_compile OBJECT consumer/main.cpp)
target_link_libraries(holonight_config_consumer_compile PRIVATE HoloNight::Config)

# Compile each installed header first in a separate translation unit.
file(GLOB public_headers CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/include/holonight/config/*.h")
list(FILTER public_headers EXCLUDE REGEX "/test_support[.]h$")
add_library(config_public_headers OBJECT)
target_link_libraries(config_public_headers PRIVATE HoloNight::Config)
foreach(header IN LISTS public_headers)
    get_filename_component(name "${header}" NAME)
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/standalone_${name}.cpp")
    file(GENERATE OUTPUT "${probe}" CONTENT "#include <holonight/config/${name}>\n")
    target_sources(config_public_headers PRIVATE "${probe}")
endforeach()
