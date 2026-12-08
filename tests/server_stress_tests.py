import os
import signal
import socket
import time
import unittest

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path

from server_fixture import (
    SHUTDOWN_TIMEOUT,
    abort_connection,
    connect,
    receive_all,
    request,
    running_server,
    stop_existing_server,
)
from test_reporter import TimestampTestResult


WORKER_COUNT = 3
CLIENT_TIMEOUT = 12.0
FD_TIMEOUT = 5.0
FD_STABLE_TIME = 0.15
CONCURRENT_CLIENTS = 24
QUEUE_SIZE = 64
BLOCKING_DELAY_MS = 15000


class ServerStressTests(unittest.TestCase):

    def setUp(self):
        # Каждый сценарий получает отдельный экземпляр сервера.
        stop_existing_server()
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.process, self.log_path = stack.enter_context(
            running_server(WORKER_COUNT)
        )
        self.addCleanup(self.shutdown_server)
        self.baseline = self.snapshot()
        self.wait_for_fds(self.baseline, "Initial FD baseline")
        print(f"Stress FD baseline (PID {self.process.pid}): "
              f"{len(self.baseline)}", flush=True)

    def shutdown_server(self):
        # Не скрываем аварийный выход или ошибки санитайзеров при остановке.
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
        code = self.process.wait(timeout=SHUTDOWN_TIMEOUT)
        self.assertEqual(code, 0, self.log_path.read_text(errors="replace"))

    def snapshot(self):
        self.assertIsNone(self.process.poll(),
                          self.log_path.read_text(errors="replace")
                          if self.process.returncode is not None else "Server exited")
        result = {}
        for entry in Path(f"/proc/{self.process.pid}/fd").iterdir():
            try:
                result[int(entry.name)] = os.readlink(entry)
            except FileNotFoundError:
                # Дескриптор мог закрыться во время чтения /proc.
                continue
        return result

    def wait_for_fds(self, expected, description, extra_sockets=0):
        deadline = time.monotonic() + FD_TIMEOUT
        stable_since = None
        previous = None
        current = {}
        while time.monotonic() < deadline:
            current = self.snapshot()
            extra = {fd: target for fd, target in current.items()
                     if fd not in expected}
            matches = (
                all(current.get(fd) == target for fd, target in expected.items())
                and len(extra) == extra_sockets
                and all(target.startswith("socket:[") for target in extra.values())
            )
            now = time.monotonic()
            if matches:
                if current != previous or stable_since is None:
                    stable_since = now
                elif now - stable_since >= FD_STABLE_TIME:
                    return
            else:
                stable_since = None
            previous = current
            time.sleep(0.025)
        self.fail(f"{description}\nExpected base: {expected}\n"
                  f"Expected extra sockets: {extra_sockets}\nCurrent: {current}")

    def assert_baseline_restored(self, description):
        self.wait_for_fds(self.baseline, description)

    @staticmethod
    def validate_response(data, expected):
        # Допустим RESULT или QUEUE с положительной позицией, затем RESULT.
        lines = data.splitlines(keepends=True)
        result = f"RESULT {expected}\n".encode()
        if len(lines) == 1 and lines[0] == result:
            return
        if len(lines) == 2 and lines[1] == result:
            queue = lines[0]
            if queue.startswith(b"QUEUE ") and queue.endswith(b"\n"):
                position = queue[6:-1]
                if position.isdigit() and int(position) > 0:
                    return
        raise AssertionError(f"Expected RESULT {expected}, received {data!r}")

    @classmethod
    def valid_request(cls, index, delay=0, half_close=False):
        # Уникальные результаты помогают выявить перепутанные ответы.
        first = index + 1
        second = -7 if index % 2 else 7
        data = f"{first} {second} {delay}\n".encode()
        with connect(timeout=CLIENT_TIMEOUT) as client:
            client.sendall(data)
            if half_close:
                client.shutdown(socket.SHUT_WR)
            cls.validate_response(receive_all(client), first * second)

    @staticmethod
    def read_queue_line(reader, position):
        line = reader.readline()
        expected = f"QUEUE {position}\n".encode()
        if line != expected:
            raise AssertionError(f"Expected {expected!r}, received {line!r}")

    def fill_queue(self, stack, count):
        # Блокируем все рабочие потоки длительными задачами.
        workers = [stack.enter_context(connect(timeout=CLIENT_TIMEOUT))
                   for _ in range(WORKER_COUNT)]
        self.wait_for_fds(self.baseline, "Worker sockets accepted",
                          extra_sockets=WORKER_COUNT)
        for client in workers:
            client.sendall(f"10 20 {BLOCKING_DELAY_MS}\n".encode())
        # Даём Event Loop обработать запросы до заполнения очереди.
        time.sleep(0.15)

        queued = []
        for index in range(count):
            client = stack.enter_context(connect(timeout=CLIENT_TIMEOUT))
            reader = stack.enter_context(client.makefile("rb"))
            first = index + 101
            client.sendall(f"{first} 11 10\n".encode())
            self.read_queue_line(reader, index + 1)
            queued.append((client, reader, first * 11))

        self.wait_for_fds(self.baseline, "All queued sockets accepted",
                          extra_sockets=WORKER_COUNT + count)
        return workers, queued

    # Цель: проверить 2000 запросов с 24 параллельными клиентами,
    # уникальность результатов и освобождение ресурсов между сериями.
    def test_stress_concurrent_requests(self):
        started = time.monotonic()
        with ThreadPoolExecutor(max_workers=CONCURRENT_CLIENTS) as executor:
            for batch in range(10):
                begin = batch * 200
                list(executor.map(self.valid_request, range(begin, begin + 200)))
                self.assert_baseline_restored(f"Concurrent batch {batch + 1}")
        elapsed = time.monotonic() - started
        print(f"Concurrent requests: 2000; elapsed: {elapsed:.3f}s; "
              f"rate including FD checks: {2000 / elapsed:.1f} req/s", flush=True)

    # Цель: проверить 64 ожидающие задачи, точные позиции QUEUE,
    # обработку всех результатов после освобождения рабочих потоков.
    def test_stress_queue_drain(self):
        with ExitStack() as stack:
            workers, queued = self.fill_queue(stack, QUEUE_SIZE)
            # Отменяем только блокирующие задачи, остальные должны завершиться.
            for client in workers:
                abort_connection(client)
            for _, reader, expected in queued:
                self.assertEqual(reader.readline(), f"RESULT {expected}\n".encode())
                self.assertEqual(reader.read(), b"")
            self.assert_baseline_restored("Queue drained")
        self.assertEqual(request(b"5 6 0\n"), b"RESULT 30\n")
        self.assert_baseline_restored("Post-queue probe")
        print(f"Queue positions and results verified: {QUEUE_SIZE}", flush=True)

    # Цель: проверить массовую отмену 48 ожидающих и 3 выполняемых задач,
    # восстановление очереди, доступность рабочих потоков и отсутствие утечек.
    def test_stress_mass_cancellation(self):
        with ExitStack() as stack:
            workers, queued = self.fill_queue(stack, 48)
            # Закрываем makefile перед RST: он удерживает ссылку на сокет.
            for client, reader, _ in queued:
                reader.close()
                abort_connection(client)
            self.wait_for_fds(self.baseline, "Queued tasks cancelled",
                              extra_sockets=WORKER_COUNT)
            # Убеждаемся, что отменённые задачи удалены из очереди.
            probe = stack.enter_context(connect(timeout=CLIENT_TIMEOUT))
            reader = stack.enter_context(probe.makefile("rb"))
            probe.sendall(b"7 8 10\n")
            self.read_queue_line(reader, 1)
            for client in workers:
                abort_connection(client)
            self.assertEqual(reader.readline(), b"RESULT 56\n")
            self.assertEqual(reader.read(), b"")
            self.assert_baseline_restored("Mass cancellation")
        self.assertEqual(request(b"5 6 0\n"), b"RESULT 30\n")
        self.assert_baseline_restored("Post-cancellation probe")
        print("Cancelled: 48 queued + 3 active tasks", flush=True)

    @classmethod
    def mixed_operation(cls, index):
        mode = index % 8
        if mode <= 4:
            cls.valid_request(index + 3000, delay=(index % 4) * 5,
                              half_close=(mode == 0))
        elif mode == 5:
            # Ошибочный запрос должен быть отвергнут, но не повредить серверу.
            with connect(timeout=CLIENT_TIMEOUT) as client:
                try:
                    client.sendall(b"10 BAD 0\n")
                    if receive_all(client) != b"":
                        raise AssertionError("Invalid request received a response")
                except ConnectionResetError:
                    pass
        elif mode == 6:
            with connect(timeout=CLIENT_TIMEOUT) as client:
                client.sendall(b"10 20 ")
                client.sendall(b"0\n")
                cls.validate_response(receive_all(client), 200)
        else:
            with connect(timeout=CLIENT_TIMEOUT) as client:
                client.sendall(b"10 ")
                abort_connection(client)

    # Цель: проверить повторные серии из 640 смешанных операций,
    # включая half-close, фрагментацию, ошибочные запросы и TCP RST.
    def test_stress_mixed_batches(self):
        started = time.monotonic()
        with ThreadPoolExecutor(max_workers=CONCURRENT_CLIENTS) as executor:
            for batch in range(10):
                begin = batch * 64
                list(executor.map(self.mixed_operation, range(begin, begin + 64)))
                self.assert_baseline_restored(f"Mixed batch {batch + 1}")
        self.assertEqual(request(b"5 6 0\n"), b"RESULT 30\n")
        self.assert_baseline_restored("Post-stress probe")
        print(f"Mixed operations: 640; elapsed: {time.monotonic() - started:.3f}s",
              flush=True)


if __name__ == "__main__":
    runner = unittest.TextTestRunner(
        verbosity=0,
        resultclass=TimestampTestResult
    )
    unittest.main(testRunner=runner)
