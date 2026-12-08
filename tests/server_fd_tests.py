import os
import signal
import socket
import time
import unittest

from contextlib import ExitStack
from pathlib import Path

from server_fixture import (
    MAX_REQUEST_SIZE,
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
FD_SETTLE_TIMEOUT = 4.0
FD_STABLE_TIME = 0.15
FD_POLL_INTERVAL = 0.025


class ServerFdTests(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        stop_existing_server()
        stack = ExitStack()
        cls.addClassCleanup(stack.close)
        cls.process, cls.log_path = stack.enter_context(
            running_server(WORKER_COUNT)
        )
        # Проверяем штатное завершение, даже если один из тестов упадёт.
        cls.addClassCleanup(cls.shutdown_server)
        cls.baseline = cls.wait_for_stable_snapshot()
        print(f"FD baseline (PID {cls.process.pid}): {len(cls.baseline)}", flush=True)

    @classmethod
    def shutdown_server(cls):
        if cls.process.poll() is None:
            cls.process.send_signal(signal.SIGTERM)
        return_code = cls.process.wait(timeout=SHUTDOWN_TIMEOUT)
        if return_code != 0:
            logs = cls.log_path.read_text(errors="replace")
            raise AssertionError(f"Server exit code: {return_code}\n{logs}")

    @classmethod
    def snapshot(cls):
        if cls.process.poll() is not None:
            logs = cls.log_path.read_text(errors="replace")
            raise AssertionError(f"Server exited unexpectedly: {cls.process.returncode}\n{logs}")

        directory = Path(f"/proc/{cls.process.pid}/fd")
        result = {}
        for entry in directory.iterdir():
            try:
                result[int(entry.name)] = os.readlink(entry)
            except FileNotFoundError:
                # Дескриптор мог закрыться между iterdir() и readlink().
                continue
        return result

    @classmethod
    def wait_for_stable_snapshot(cls):
        deadline = time.monotonic() + FD_SETTLE_TIMEOUT
        previous = None
        stable_since = None
        while time.monotonic() < deadline:
            current = cls.snapshot()
            now = time.monotonic()
            if current != previous:
                previous = current
                stable_since = now
            elif now - stable_since >= FD_STABLE_TIME:
                return current
            time.sleep(FD_POLL_INTERVAL)
        raise AssertionError(f"FD baseline did not stabilize: {previous}")

    def wait_for_fds(self, predicate, description):
        deadline = time.monotonic() + FD_SETTLE_TIMEOUT
        stable_since = None
        previous = None
        current = {}
        while time.monotonic() < deadline:
            current = self.snapshot()
            now = time.monotonic()
            if predicate(current):
                if current != previous or stable_since is None:
                    stable_since = now
                elif now - stable_since >= FD_STABLE_TIME:
                    return
            else:
                stable_since = None
            previous = current
            time.sleep(FD_POLL_INTERVAL)

        added = {fd: target for fd, target in current.items()
                 if self.baseline.get(fd) != target}
        missing = {fd: target for fd, target in self.baseline.items()
                   if current.get(fd) != target}
        self.fail(
            f"{description}\n"
            f"Baseline ({len(self.baseline)}): {self.baseline}\n"
            f"Current ({len(current)}): {current}\n"
            f"Added/changed: {added}\n"
            f"Missing/replaced: {missing}"
        )

    def assert_baseline_restored(self, description):
        self.wait_for_fds(lambda current: current == self.baseline, description)

    def assert_accepted_clients(self, count):
        # Проверяем, что сервер действительно принял все соединения,
        # прежде чем разрывать их или ожидать тайм-аут.
        def accepted(current):
            if any(current.get(fd) != target for fd, target in self.baseline.items()):
                return False
            extra = [target for fd, target in current.items()
                     if fd not in self.baseline]
            return len(extra) == count and all(
                target.startswith("socket:[") for target in extra
            )

        self.wait_for_fds(accepted, f"Expected {count} accepted client sockets")

    def assert_rejected(self, client):
        try:
            self.assertEqual(receive_all(client), b"")
        except ConnectionResetError:
            pass

    # Цель: проверить освобождение дескрипторов после 100 корректных запросов.
    def test_fd_normal_requests(self):
        for batch in range(5):
            for i in range(1, 21):
                self.assertEqual(request(f"{i} 2 0\n".encode()),
                                 f"RESULT {i * 2}\n".encode())
            self.assert_baseline_restored(f"Normal request batch {batch + 1}")

    # Цель: проверить освобождение дескрипторов при ошибочных,
    # незавершённых и слишком длинных запросах.
    def test_fd_invalid_requests(self):
        for batch in range(5):
            for data in (b"10 ABC 0\n", b"10 20 -1\n", b"10 20 ",
                         b" " * (MAX_REQUEST_SIZE + 1)):
                with connect() as client:
                    try:
                        client.sendall(data)
                        client.shutdown(socket.SHUT_WR)
                        self.assert_rejected(client)
                    except ConnectionResetError:
                        pass
            self.assert_baseline_restored(f"Invalid request batch {batch + 1}")

    # Цель: проверить закрытие дескрипторов неактивных клиентов
    # после истечения тайм-аута чтения запроса.
    def test_fd_idle_timeouts(self):
        with ExitStack() as stack:
            clients = [stack.enter_context(connect(timeout=6.0))
                       for _ in range(8)]
            self.assert_accepted_clients(len(clients))
            for client in clients:
                self.assertEqual(receive_all(client), b"")
            # Клиентские сокеты ещё открыты: сервер обязан закрыть свои сам.
            self.assert_baseline_restored("Idle client timeouts")

    # Цель: проверить освобождение дескрипторов при TCP RST
    # до отправки полного запроса, после подтверждённого accept().
    def test_fd_reset_connections(self):
        for batch in range(3):
            with ExitStack() as stack:
                clients = [stack.enter_context(connect()) for _ in range(12)]
                self.assert_accepted_clients(len(clients))
                for client in clients:
                    abort_connection(client)
            self.assert_baseline_restored(f"TCP RST batch {batch + 1}")

    # Цель: проверить освобождение дескрипторов при отмене ожидающих
    # и выполняемых задач, не дожидаясь окончания длительных вычислений.
    def test_fd_cancel_tasks(self):
        for batch in range(3):
            with ExitStack() as stack:
                workers = [stack.enter_context(connect()) for _ in range(WORKER_COUNT)]
                self.assert_accepted_clients(WORKER_COUNT)
                for client in workers:
                    client.sendall(b"10 20 15000\n")

                queued = stack.enter_context(connect())
                queued.sendall(b"7 8 15000\n")
                with queued.makefile("rb") as reader:
                    self.assertEqual(reader.readline(), b"QUEUE 1\n")
                self.assert_accepted_clients(WORKER_COUNT + 1)

                abort_connection(queued)
                self.assert_accepted_clients(WORKER_COUNT)

                # Задача после отменённой должна получить первую позицию.
                replacement = stack.enter_context(connect())
                replacement.sendall(b"9 10 15000\n")
                with replacement.makefile("rb") as reader:
                    self.assertEqual(reader.readline(), b"QUEUE 1\n")
                self.assert_accepted_clients(WORKER_COUNT + 1)
                abort_connection(replacement)
                self.assert_accepted_clients(WORKER_COUNT)

                for client in workers:
                    abort_connection(client)
                self.assert_baseline_restored(f"Cancelled task batch {batch + 1}")

                # Дополнительно убеждаемся, что рабочие потоки освободились.
                self.assertEqual(request(b"5 6 0\n", timeout=3.0), b"RESULT 30\n")
                self.assert_baseline_restored(f"Post-cancellation batch {batch + 1}")

    # Цель: проверить отсутствие накопления дескрипторов при повторном
    # использовании сервером одних и тех же номеров fd в смешанных сериях.
    def test_fd_mixed_batches(self):
        for batch in range(5):
            with ExitStack() as stack:
                idle = [stack.enter_context(connect()) for _ in range(4)]
                self.assert_accepted_clients(len(idle))
                for _ in range(10):
                    self.assertEqual(request(b"3 7 0\n"), b"RESULT 21\n")
                self.assert_accepted_clients(len(idle))
                for client in idle:
                    abort_connection(client)
            self.assert_baseline_restored(f"Mixed request batch {batch + 1}")


if __name__ == "__main__":
    runner = unittest.TextTestRunner(
        verbosity=0,
        resultclass=TimestampTestResult
    )
    unittest.main(testRunner=runner)
