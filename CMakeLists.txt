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

# ========================================
# SERVER
# ========================================

add_executable(socket_basic
    Socket/src/socket_basic.cpp
)

target_include_directories(socket_basic PRIVATE
    Socket/include
)

target_compile_options(socket_basic PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(socket_basic PRIVATE
    Threads::Threads
)

# ========================================
# CLIENT
# ========================================

add_executable(client_basic
    Client/src/client_basic.cpp
)

target_include_directories(client_basic PRIVATE
    Client/include
)

target_compile_options(client_basic PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(client_basic PRIVATE
    Threads::Threads
)

# ========================================
# REACTOR
# ========================================

add_executable(reactor_epoll
    Reactor/src/reactor_epoll.cpp
    Utility/src/my_utils.cpp
)

target_include_directories(reactor_epoll PRIVATE
    Reactor/include
    Utility/include
)

target_compile_options(reactor_epoll PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(reactor_epoll PRIVATE
    Threads::Threads
)

# ========================================
# SOCKET_EPOLL
# ========================================
add_executable(socket_epoll
    Socket/src/socket_epoll.cpp
    Socket/src/TcpServer.cpp
    Socket/src/EventLoop.cpp
    Socket/src/ThreadPool.cpp
    Socket/src/ConnectionManager.cpp
    Reactor/src/EpollPoller.cpp
    Utility/src/my_utils.cpp
)

target_include_directories(socket_epoll PRIVATE
    Socket/include
    Reactor/include
    Utility/include
)

target_compile_options(socket_epoll PRIVATE -Wall -Wextra)

target_link_libraries(socket_epoll PRIVATE Threads::Threads)