# Минимальная поддерживаемая версия CMake
cmake_minimum_required(VERSION 3.20)

# Название проекта, версия и используемый язык
project(ServerClient VERSION 1.0 LANGUAGES CXX)

# Отключение нестандартных расширений компилятора
# Требования к стандарту языка C++
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Подключение поддержки многопоточности
set(THREADS_PREFER_PTHREAD_FLAG TRUE)
find_package(Threads REQUIRED)

# Поиск Boost (заголовочные библиотеки)
find_package(Boost 1.83 REQUIRED CONFIG)
message(STATUS "Boost version: ${Boost_VERSION}")

# ========================================
# SOCKET_EPOLL
# ========================================
add_executable(socket_epoll
    Socket/src/socket_epoll.cpp
    Socket/src/TcpServer.cpp
    Socket/src/EventLoop.cpp
    Socket/src/WorkerPool.cpp
    Socket/src/ConnectionManager.cpp
    Socket/src/SignalFd.cpp
    Reactor/src/EpollPoller.cpp
    Utility/src/Utils.cpp
)

target_include_directories(socket_epoll PRIVATE
    Socket/include
    Reactor/include
    Utility/include
)

target_compile_options(socket_epoll PRIVATE -Wall -Wextra)

target_link_libraries(socket_epoll PRIVATE Threads::Threads)

# ========================================
# BOOST ASIO INTRO (учебный пример)
# ========================================
add_executable(boost_asio_intro examples/boost_asio_intro.cpp)

target_compile_options(boost_asio_intro PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(boost_asio_intro PRIVATE Boost::headers Threads::Threads)

# ========================================
# AUTOMATED TESTS
# ========================================

include(CTest)

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")

    find_package(Python3 REQUIRED COMPONENTS Interpreter)

    add_test(
        NAME server_integration_tests
        COMMAND
            "${Python3_EXECUTABLE}"
            -u
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_all_tests.py"
    )

    set_tests_properties(
        server_integration_tests
        PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            ENVIRONMENT "SOCKET_EPOLL_PATH=$<TARGET_FILE:socket_epoll>"
            TIMEOUT 120
            RUN_SERIAL TRUE
    )

    find_program(BASH_EXECUTABLE NAMES bash REQUIRED)

    # Модульные тесты используют флаги сборки CMake, включая санитайзеры.
    function(add_cpp_test_suite name)
        add_executable(${name} ${ARGN})
        target_include_directories(${name} PRIVATE
            Socket/include Reactor/include Utility/include
        )
        target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic)
        target_link_libraries(${name} PRIVATE Threads::Threads)
        add_test(NAME ${name}
            COMMAND "${BASH_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_${name}.sh"
                    "$<TARGET_FILE:${name}>"
        )
        set_tests_properties(${name} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            LABELS unit
            TIMEOUT 240
        )
    endfunction()

    add_cpp_test_suite(unique_fd_tests tests/unique_fd_tests.cpp)
    add_cpp_test_suite(event_loop_send_tests
        tests/event_loop_send_tests.cpp
        Socket/src/EventLoop.cpp
        Socket/src/ConnectionManager.cpp
        Socket/src/WorkerPool.cpp
        Reactor/src/EpollPoller.cpp
        Utility/src/Utils.cpp
    )
    target_link_options(event_loop_send_tests PRIVATE
        -Wl,--wrap=send -Wl,--wrap=epoll_ctl
    )
    set_tests_properties(event_loop_send_tests PROPERTIES LABELS "unit;fault")

    add_cpp_test_suite(signal_fd_tests
        tests/signal_fd_tests.cpp Socket/src/SignalFd.cpp
    )
    target_link_options(signal_fd_tests PRIVATE
        -Wl,--wrap=signalfd -Wl,--wrap=pthread_sigmask
    )

    add_cpp_test_suite(logging_tests
        tests/logging_tests.cpp Utility/src/Utils.cpp
    )
    target_link_options(logging_tests PRIVATE
        -Wl,--wrap=localtime_r -Wl,--wrap=strftime -Wl,--wrap=snprintf
        -Wl,--wrap=__snprintf_chk
    )

    # Fault Injection собирает отдельную временную копию.
    add_test(NAME server_fault_tests
        COMMAND "${Python3_EXECUTABLE}" -u
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/server_fault_tests.py"
                "--cxx=${CMAKE_CXX_COMPILER}"
                "--build-type=$<CONFIG>"
                "--cxx-flags=${CMAKE_CXX_FLAGS}"
                "--linker-flags=${CMAKE_EXE_LINKER_FLAGS}"
    )
    set_tests_properties(server_fault_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        LABELS fault
        TIMEOUT 360
        RUN_SERIAL TRUE
    )
    set_tests_properties(server_integration_tests PROPERTIES LABELS integration)
endif()
