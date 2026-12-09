# ServerClient — Multithreaded TCP Server

[English](README.md) | [Русский](README.ru.md)

A C++17 learning project implementing an event-driven TCP server for Linux. It combines non-blocking socket I/O, a fixed-size worker pool, RAII-based resource management, and automated regression tests.

The server accepts two integers and a processing delay in milliseconds, computes their product in a worker thread, returns the result, and closes the connection. When the available workers are occupied, it reports the request's initial waiting-queue position.

## Educational purpose

The main goal of this project is to study modern C++ in practice by building a multithreaded TCP server that computes the product of two numbers. Some functionality, architectural abstractions, error-handling paths and test scenarios are deliberately more elaborate than the simple application task requires. This additional complexity is motivated by the learning process: it provides opportunities to practice RAII, move semantics, multithreading, synchronization, exception safety, Linux system programming and automated testing. It is not intended as a claim that every abstraction would be necessary in a minimal production implementation.

## Architecture

```mermaid
flowchart LR
    C[TCP clients] <-->|TCP| E[EventLoop]
    E <-->|readiness events| P[EpollPoller]
    E <-->|connections and buffers| M[ConnectionManager]
    E -->|submit / cancel| W[WorkerPool]
    W -->|eventfd notification| P
    W -->|result queue| E
    S[SignalFd] -->|SIGINT / SIGTERM| P
```

| Component | Responsibility |
| --- | --- |
| `TcpServer` | Creates the listening socket, initializes components and registers descriptors. |
| `EventLoop` | Dispatches events, accepts connections, parses requests, manages partial writes and read deadlines. |
| `IEventPoller` / `EpollPoller` | Abstract readiness interface and its Linux `epoll` implementation. |
| `ConnectionManager` | Owns client connections, buffers, connection IDs, states and deadlines. |
| `WorkerPool` | Owns worker threads, queued and active tasks, result queue, cancellation and exception propagation. |
| `SignalFd` | Receives shutdown signals through `signalfd` and restores the original thread signal mask. |
| `UniqueFd` | Move-only RAII owner of a Linux file descriptor. |
| `Utils` | Timestamped logging, fatal-error reporting and preservation of `errno`. |

### Concurrency and resource management

- A single event-loop thread handles network I/O; worker threads perform delayed computations without accessing client sockets.
- The worker pool uses a mutex and condition variables for task dispatch, cancellation and shutdown. Computation occurs outside the mutex-protected critical section.
- Workers notify the event loop through `eventfd`; results are associated with unique connection IDs rather than reusable socket descriptor numbers.
- The event loop handles partial writes, `EINTR`, `EAGAIN` / `EWOULDBLOCK`, TCP half-close, and client disconnects. Socket sends use `MSG_NOSIGNAL`.
- Pending and active tasks can be cancelled when the corresponding connection is removed. Results for removed connections are ignored.
- Read deadlines use `std::chrono::steady_clock`. Worker exceptions are propagated to the event loop; worker threads are joined on shutdown, including partial-construction failure paths.
- `SIGINT` and `SIGTERM` initiate shutdown. Outstanding work is cancelled rather than drained to completion.

## Requirements

- Linux with `epoll`, `eventfd`, `signalfd`, and `accept4`.
- C++17 compiler and CMake 3.20 or newer. The test suite has been exercised with GCC 13.3.0 on Linux.
- For tests: Python 3, Bash, GNU coreutils (`stdbuf`, `timeout`), a GNU-compatible linker supporting `--wrap`, and `/proc` access. The logging tests target glibc (including its fortified `snprintf` variant).
- For sanitizer checks: GCC with the AddressSanitizer, UndefinedBehaviorSanitizer, LeakSanitizer and ThreadSanitizer runtimes, and `pgrep`.

On Debian/Ubuntu, a typical starting point is:

```bash
sudo apt update
sudo apt install -y build-essential cmake python3 bash coreutils procps
```

Use a Linux VM or container when developing on macOS or Windows. The native server is Linux-specific.

## Build and run

Run commands from the repository root.

```bash
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build/linux -j
./build/linux/socket_epoll
```

The default worker count is **3**. Pass a single integer argument to select a count between 1 and 100:

```bash
./build/linux/socket_epoll 8
```

The server binds to all IPv4 interfaces on TCP port **8080**. Use a trusted local environment; do not expose this learning project to the public Internet.

Stop the server with Ctrl+C or send `SIGTERM` to its process. Stop any manually started instance before running automated tests.

### Shutdown behavior

Ctrl+C normally sends `SIGINT` to the foreground process. Both `SIGINT` and `SIGTERM` are received through `signalfd`; the event loop returns and resource cleanup begins.

During `WorkerPool` cleanup:

- `stopping_` is set under the mutex, and queued tasks are removed without being executed.
- Both condition variables are notified. Idle workers wake up, and workers waiting for `delay_ms` stop waiting when they observe the shutdown flag.
- Cancellation is cooperative: threads are not forcibly terminated. A multiplication already in progress may finish; the worker checks `stopping_` before publishing its result and discards the result if shutdown has begun.
- Every joinable worker thread is joined before the pool is destroyed. RAII then releases owned resources.

Here, `join()` means waiting for a worker thread to exit after the stop request; it does **not** mean processing all queued tasks to completion. The server does not guarantee a response to every accepted request during shutdown.

### Default configuration

The constants are defined in [`Socket/include/ServerConstants.hpp`](Socket/include/ServerConstants.hpp).

| Setting | Default |
| --- | ---: |
| TCP port | 8080 |
| Listen backlog | 128 |
| Worker count | 3 (allowed range: 1–100) |
| Maximum request line length (excluding LF) | 1024 bytes |
| Absolute request-read timeout | 3 seconds |
| Maximum epoll events per wait | 64 |
| Maximum epoll wait timeout | 1000 ms |

The listen backlog is not a cap on active client connections or the worker task queue. The read deadline applies to request reception, not to the subsequent processing delay. The port is a compile-time constant; the integration test fixture also expects port 8080.

## TCP protocol

The protocol is plain text over TCP, with one request per connection. A request consists of three whitespace-separated signed `int` values followed by a line feed (`\n`):

```text
<first> <second> <delay_ms>\n
```

The delay must be non-negative. On the tested Linux platform the operands are 32-bit integers; their product is calculated as a signed 64-bit integer.

A successful response has the form:

```text
RESULT <product>\n
```

If no worker capacity is immediately available, the server first sends:

```text
QUEUE <position>\n
```

`position` is the initial one-based waiting-queue position at submission. It is not a live position update. The result follows when processing finishes, and the server closes the connection. TCP does not preserve message boundaries: a client must parse newline-delimited records rather than assume that each `recv()` returns exactly one message.

Invalid requests, excessive request length and expired read deadlines cause the connection to be closed; no structured error response is guaranteed. Additional requests on the same connection are not processed.

### Example client

With the server running, execute in a separate terminal:

```bash
python3 - <<'PY'
import socket

with socket.create_connection(('127.0.0.1', 8080)) as sock:
    sock.sendall(b'12 7 500\n')
    with sock.makefile('r', encoding='ascii') as response:
        for line in response:
            print(line, end='')
PY
```

Expected output with an available worker (after the processing delay):

```text
RESULT 84
```

An initially queued request may also receive a `QUEUE` line before the result.

## Automated tests

CTest is the unified entry point for all six suites (97 individual scenarios).

| CTest suite | Scenarios | Scope |
| --- | ---: | --- |
| `server_integration_tests` | 45 | Protocol, timeouts, concurrency, shutdown, CLI, descriptor checks and stress tests |
| `unique_fd_tests` | 13 | Ownership, move operations, cleanup, descriptor zero and `errno` |
| `event_loop_send_tests` | 12 | Partial writes, queue/result overlap, EPIPE and injected `epoll_ctl` failures |
| `signal_fd_tests` | 8 | Signal delivery, mask restoration, descriptor flags and injected failures |
| `logging_tests` | 10 | Timestamp format, error reporting, fallback paths, `errno` and concurrency |
| `server_fault_tests` | 9 | Worker creation failures, worker exceptions, cancellation and eventfd notification failure |
| **Total** | **97** | |

### Normal (Debug) checks

```bash
set -o pipefail
{
    cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON &&
    cmake --build build/linux -j &&
    ctest --test-dir build/linux -V --no-tests=error
} 2>&1 | tee test_results.log
```

CTest reports six suites, not 97 individually registered tests. Each suite prints its own scenario results. A successful complete run should end with `100% tests passed, 0 tests failed out of 6`.

Individual groups can be selected using `ctest --test-dir build/linux -R logging_tests -V`; use `-L unit`, `-L integration`, or `-L fault` to select by label. The labels overlap: the event-loop suite is both `unit` and `fault`.

### Sanitizers

```bash
set -o pipefail
bash tests/run_sanitizers.sh all 2>&1 | tee sanitizer_results.log
```

The script builds and tests two separate configurations:

- `asan-ubsan`: AddressSanitizer and UndefinedBehaviorSanitizer, with leak detection enabled.
- `tsan`: ThreadSanitizer, including deadlock detection.

Each mode runs all 97 scenarios. Fault-injection binaries inherit compiler and linker flags from the main build. The script checks CTest exit status, diagnostic report files and remaining `socket_epoll` processes. For a single mode, pass `asan-ubsan` or `tsan` instead of `all`.

### Release checks

```bash
set -o pipefail
{
    cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON &&
    cmake --build build/release -j &&
    ctest --test-dir build/release -V --no-tests=error
} 2>&1 | tee release_test_results.log
```

For a server-only Release build, use a separate build directory and disable tests:

```bash
cmake -S . -B build/server-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build/server-release -j
./build/server-release/socket_epoll
```

### Verification status (2026-12-08)

| Configuration | Passed scenarios |
| --- | ---: |
| Debug | 97/97 |
| ASan + UBSan + LSan | 97/97 |
| TSan | 97/97 |
| Release | 97/97 |

All 97 scenarios passed in each of the four configurations after the final correction to the logging test harness (support for fortified `__snprintf_chk`), for a total of 388 successful scenario executions. The final sanitizer runs reported no sanitizer diagnostics or remaining server processes.

In the Release run, the concurrent stress scenario completed 2,000 requests at approximately 888 requests/s, including descriptor checks. The baseline descriptor count was 7. These are local observations, not a production capacity guarantee. Executing every scenario under sanitizers is not equivalent to 100% source-code coverage.

## Repository layout

```text
CMakeLists.txt
Socket/
  include/       Server, worker pool, connection and protocol types
  src/           Entry point and server implementation
Reactor/
  include/       Poller interface and epoll adapter
  src/           epoll implementation
Utility/
  include/       UniqueFd and logging interfaces
  src/           Logging implementation
tests/           C++ tests, Python integration tests and Bash runners
```

## Known limitations

This is an educational server, not a production-ready public service.

- No application-level cap on the number of open client connections or queued tasks; resource exhaustion and backpressure remain future work.
- Fixed-size worker pool and compile-time port; no runtime reconfiguration.
- Plain IPv4 TCP without TLS, authentication or authorization.
- The request-read deadline does not limit processing duration or stalled response writes.
- Repeated shutdown signals arriving during cleanup are not separately covered by the current shutdown tests. A pending signal may be delivered when the original mask is restored.
- `MSG_NOSIGNAL` protects client socket writes, not logging to a closed external stdout/stderr pipe.
- Linux-specific APIs and glibc/GNU-oriented test tooling; portability and long-duration soak testing are outside the current scope.

The project demonstrates the Reactor pattern, thread-pool synchronization, RAII, exception safety, TCP stream handling, and deterministic fault-injection testing.
