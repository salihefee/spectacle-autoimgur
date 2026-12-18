cmake_minimum_required(VERSION 3.16)
project(spectacle_autoimgur LANGUAGES C)

find_package(PkgConfig REQUIRED)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.56)
pkg_check_modules(CJSON REQUIRED IMPORTED_TARGET libcjson>=1.7.12)

pkg_check_modules(DESKTOP REQUIRED IMPORTED_TARGET gdk-pixbuf-2.0 gio-unix-2.0)

function(add_uploader target)
    add_executable(${target} main.c watch.c upload.c notification.c)
    target_compile_features(${target} PRIVATE c_std_11)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(${target} PRIVATE PkgConfig::CURL PkgConfig::CJSON PkgConfig::DESKTOP)
endfunction()

add_uploader(spectacle_autoimgur)
install(TARGETS spectacle_autoimgur RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    add_uploader(test_uploader)
    target_compile_definitions(test_uploader PRIVATE LOCAL_TEST_SERVER)
    add_test(NAME integration COMMAND dbus-run-session -- "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.py" $<TARGET_FILE:test_uploader>
        $<TARGET_FILE:spectacle_autoimgur>)
    set_tests_properties(integration PROPERTIES TIMEOUT 45)
endif()
