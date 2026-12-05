cmake_minimum_required(VERSION 3.16)
project(vanadium_agent LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(vanadium-agent
    main.cpp
    ControlClient.cpp
    ControlClient.h
    DxgiCapturer.cpp
    DxgiCapturer.h
    JpegEncoder.cpp
    JpegEncoder.h
    ImageWriter.cpp
    ImageWriter.h
    FastVncServer.cpp
    FastVncServer.h
)

if(WIN32)
    target_link_libraries(vanadium-agent PRIVATE
        ws2_32
        d3d11
        dxgi
        windowscodecs
        ole32
        oleaut32
        user32
        gdi32
    )
endif()

if(MSVC)
    target_compile_options(vanadium-agent PRIVATE /W4 /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(vanadium-agent PRIVATE -Wall -Wextra)
endif()
