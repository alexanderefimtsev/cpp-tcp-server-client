import os
import socket
import struct
import subprocess
import tempfile
import time
import sys

from pathlib import Path
from contextlib import contextmanager


PROJECT_ROOT = Path(__file__).resolve().parents[1]
# CTest передаёт путь к собранному серверу через переменную окружения.
# При прямом запуске тестов сохраняем прежний путь по умолчанию.
SERVER_PATH = Path(
    os.environ.get(
        "SOCKET_EPOLL_PATH",
        str(PROJECT_ROOT / "build/linux/socket_epoll")
    )
).resolve()

HOST = "127.0.0.1"
PORT = 8080

TIMEOUT = 3.0
STARTUP_TIMEOUT = 5.0
SHUTDOWN_TIMEOUT = 3.0

DEFAULT_WORKER_COUNT = 3
MAX_REQUEST_SIZE = 1024


# Историческое имя оставлено для совместимости с существующими тестами.
# Никогда не останавливаем чужой процесс: занятый порт означает ошибку.
def stop_existing_server():
    # Проверяем доступность серверного порта.
    with socket.socket(
        socket.AF_INET, socket.SOCK_STREAM
    ) as sock:

        sock.setsockopt(
            socket.SOL_SOCKET,
            socket.SO_REUSEADDR,
            1
        )

        try:
            sock.bind(("0.0.0.0", PORT))

        except OSError as error:
            raise RuntimeError(
                f"Port {PORT} is unavailable."
            ) from error


# Запускает сервер и управляет временем его жизни.
@contextmanager
def running_server(worker_count=DEFAULT_WORKER_COUNT):
    with tempfile.TemporaryDirectory() as directory:
        log_path = Path(directory) / "server.log"

        command = [
            "stdbuf",
            "-oL",
            "-eL",
            str(SERVER_PATH)
        ]

        if worker_count is not None:
            command.append(str(worker_count))

        with log_path.open("wb") as log:
            process = subprocess.Popen(
                command,
                stdout=log,
                stderr=subprocess.STDOUT
            )

        body_failed = True
        try:
            deadline = time.monotonic() + STARTUP_TIMEOUT

            while True:
                logs = log_path.read_text(errors="replace")

                if process.poll() is not None:
                    raise RuntimeError(
                        "Server terminated unexpectedly"
                    )

                if "Server is listening..." in logs:
                    break

                if time.monotonic() >= deadline:
                    raise TimeoutError(
                        "Server startup timeout"
                    )

                time.sleep(0.05)

            yield process, log_path
            body_failed = False

        except BaseException:
            print("\n--- Server log ---", file=sys.stderr)
            print(
                log_path.read_text(errors="replace"),
                file=sys.stderr
            )
            raise

        finally:
            # Завершаем только созданный этой фикстурой процесс.
            # Не скрываем ошибку завершения и не подменяем исходное исключение.
            shutdown_error = None
            try:
                if process.poll() is None:
                    process.terminate()
                try:
                    code = process.wait(timeout=SHUTDOWN_TIMEOUT)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=SHUTDOWN_TIMEOUT)
                    shutdown_error = RuntimeError("Server shutdown timeout; SIGKILL required")
                else:
                    if code != 0:
                        shutdown_error = RuntimeError(f"Server exit code: {code}")
            except Exception as error:
                shutdown_error = error
            if shutdown_error is not None:
                print(f"Server cleanup error: {shutdown_error}", file=sys.stderr)
                print(log_path.read_text(errors="replace"), file=sys.stderr)
                if not body_failed:
                    raise shutdown_error


# Создаёт клиентское TCP-соединение.
def connect(timeout=TIMEOUT):
    return socket.create_connection(
        (HOST, PORT),
        timeout=timeout
    )


# Получает все данные до закрытия направления
# передачи сервером.
def receive_all(sock):
    result = bytearray()

    while True:
        data = sock.recv(4096)

        if not data:
            break

        result.extend(data)

    return bytes(result)


# Отправляет запрос и получает полный ответ.
def request(data, timeout=TIMEOUT):
    with connect(timeout) as sock:
        sock.sendall(data)
        return receive_all(sock)


# Принудительно разрывает соединение через TCP RST.
def abort_connection(sock):
    sock.setsockopt(
        socket.SOL_SOCKET,
        socket.SO_LINGER,
        struct.pack("ii", 1, 0)
    )

    sock.close()