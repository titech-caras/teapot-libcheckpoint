function(teapot_configure_dift_wrapper_target target)
    target_include_directories(${target} PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>"
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    target_compile_options(${target} PRIVATE -fno-stack-protector -UNDEBUG)
    target_compile_definitions(${target} PRIVATE
        DIFT_XOR_MASK=${DIFT_XOR_MASK}
        ${DIFT_RANGE_DEFS})
    if(TEAPOT_RISCV_PROFILE STREQUAL "lp64-pure")
        # zlib wrappers must obey the same real compiler ABI/ISA check.
        target_compile_definitions(${target} PRIVATE TEAPOT_RISCV_LP64_PURE)
        target_compile_options(${target} PRIVATE
            -include "${PROJECT_SOURCE_DIR}/include/config.h")
    endif()
endfunction()

if(TEAPOT_BUILD_DIFT_ZLIB_WRAPPERS)
    find_package(ZLIB 1.2.6 REQUIRED)
    if(ZLIB_FOUND)
        add_library(checkpoint_dift_zlib_wrappers src/dift_wrappers/dift_zlib_wrappers.c)
        teapot_configure_dift_wrapper_target(checkpoint_dift_zlib_wrappers)
        target_link_libraries(checkpoint_dift_zlib_wrappers PUBLIC ZLIB::ZLIB)
        install(TARGETS checkpoint_dift_zlib_wrappers ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    endif()
endif()
