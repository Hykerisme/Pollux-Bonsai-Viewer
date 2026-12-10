cmake_minimum_required(VERSION 3.20)
project(pollux_bonsai_viewer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Local toolchain defaults (can be overridden via -D flags)
set(SDL3_ROOT "C:/Compilers/SDL3-devel-3.4.2-mingw/SDL3-3.4.2/x86_64-w64-mingw32" CACHE PATH "SDL3 MinGW x64 root")
set(SDL3_TTF_ROOT "C:/Compilers/SDL3_ttf-devel-3.2.2-mingw/SDL3_ttf-3.2.2/x86_64-w64-mingw32" CACHE PATH "SDL3_ttf MinGW x64 root")
set(YAML_CPP_ROOT "C:/Compilers/cpp-yml" CACHE PATH "yaml-cpp root")
set(YAML_CPP_BUILD_DIR "${YAML_CPP_ROOT}/build" CACHE PATH "yaml-cpp MinGW build dir")

add_executable(pollux_bonsai_viewer
    src/main.cpp
    src/viewer_imu.cpp
    src/viewer_io.cpp
    src/viewer_renderer.cpp
    src/expr_eval.cpp
    src/ui_kit.cpp
)

target_include_directories(pollux_bonsai_viewer PRIVATE
    src
    "${SDL3_ROOT}/include"
    "${SDL3_TTF_ROOT}/include"
    "${YAML_CPP_ROOT}/include"
)

target_link_directories(pollux_bonsai_viewer PRIVATE
    "${SDL3_ROOT}/lib"
    "${SDL3_TTF_ROOT}/lib"
    "${YAML_CPP_BUILD_DIR}"
)

target_link_libraries(pollux_bonsai_viewer PRIVATE
    SDL3
    SDL3_ttf
    yaml-cpp
)

if (MINGW)
    target_compile_options(pollux_bonsai_viewer PRIVATE -Wall -Wextra -Wno-unused-parameter -O2)
endif()

# Hide console terminal window on Windows GUI launch
set_target_properties(pollux_bonsai_viewer PROPERTIES WIN32_EXECUTABLE TRUE)

if (MINGW)
    get_filename_component(MINGW_RUNTIME_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
endif()

# Copy required runtime DLLs next to the built executable (strictly inside workspace build dir)
add_custom_command(TARGET pollux_bonsai_viewer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SDL3_ROOT}/bin/SDL3.dll" "$<TARGET_FILE_DIR:pollux_bonsai_viewer>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SDL3_TTF_ROOT}/bin/SDL3_ttf.dll" "$<TARGET_FILE_DIR:pollux_bonsai_viewer>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${YAML_CPP_BUILD_DIR}/libyaml-cpp.dll" "$<TARGET_FILE_DIR:pollux_bonsai_viewer>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MINGW_RUNTIME_DIR}/libstdc++-6.dll" "$<TARGET_FILE_DIR:pollux_bonsai_viewer>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MINGW_RUNTIME_DIR}/libgcc_s_seh-1.dll" "$<TARGET_FILE_DIR:pollux_bonsai_viewer>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MINGW_RUNTIME_DIR}/libwinpthread-1.dll" "$<TARGET_FILE_DIR:pollux_bonsai_viewer>"
)
