cmake_minimum_required(VERSION 3.16)

project(libcheckpoint C ASM)

include(CTest)

# Require declarations in every C archive and fixture, including on compilers
# older than GCC 14 which otherwise only warn before deleting unreachable calls.
# (The DFSan wrapper unit is C++ built by the C compiler: DfsanWrappers.cmake.)
add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:C>,$<NOT:$<BOOL:$<TARGET_PROPERTY:TEAPOT_COMPILE_AS_CXX>>>>:-Werror=implicit-function-declaration>")

include(GNUInstallDirs)
include(cmake/Options.cmake)
include(cmake/TargetArchitecture.cmake)
include(cmake/DiftLayout.cmake)
include(cmake/RuntimeTargets.cmake)
include(cmake/DiftWrappers.cmake)
include(cmake/DfsanWrappers.cmake)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    PATTERN "aarch64_shadow_stack.h" EXCLUDE)
install(FILES include/aarch64_shadow_stack.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT checkpoint-config)

# The guarded-copy linker script of the aarch64-bti-pac target. Software mode
# needs no layout: its indirect-target check tests only the marker pair.
install(FILES
    cmake/AArch64Bti.ld
    DESTINATION "${CMAKE_INSTALL_DATADIR}/libcheckpoint/cmake")
