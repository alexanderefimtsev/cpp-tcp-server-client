import re
import signal
import subprocess
import time
import unittest

from pathlib import Path
from contextlib import ExitStack

from server_fixture import (
    SERVER_PATH,
    SHUTDOWN_TIMEOUT,
    connect,
    request,
    receive_all,
    running_server,
    stop_existing_server
)

from test_reporter import TimestampTestResult


class ServerShutdownTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        stop_existing_server()

    def assert_shutdown(self, process, log_path, sig):
        started = time.monotonic()

        process.send_signal(sig)

        return_code = process.wait(
            timeout=SHUTDOWN_TIMEOUT
        )

        elapsed = time.monotonic() - started

        logs = log_path.read_text(errors="replace")

        self.assertEqual(return_code, 0, logs)
        self.assertLess(elapsed, SHUTDOWN_TIMEOUT)

        self.assertIn(
            f"{sig.name} received.",
            logs
        )

    def assert_connection_closed(self, client):
        client.settimeout(1.0)

        try:
            self.assertEqual(receive_all(client), b"")
        except ConnectionResetError:
            pass

    # Цель: проверить корректное завершение сервера
    # при получении сигнала SIGINT.
    def test_shutdown_sigint(self):
        with running_server() as (process, log_path):
            self.assert_shutdown(
                process, log_path, signal.SIGINT
            )

    # Цель: проверить корректное завершение сервера
    # при получении сигнала SIGTERM.
    def test_shutdown_sigterm(self):
        with running_server() as (process, log_path):
            self.assert_shutdown(
                process, log_path, signal.SIGTERM
            )

    # Цель: проверить завершение сервера
    # при наличии неактивных клиентских соединений.
    def test_shutdown_idle_clients(self):
        with running_server() as (process, log_path):
            with ExitStack() as stack:
                clients = [
                    stack.enter_context(connect())
                    for _ in range(3)
                ]

                time.sleep(0.1)

                self.assert_shutdown(
                    process, log_path, signal.SIGTERM
                )

                for client in clients:
                    self.assert_connection_closed(client)

    # Цель: проверить досрочное завершение
    # выполняемой длительной задачи.
    def test_shutdown_active_tasks(self):
        with running_server() as (process, log_path):
            with connect() as client:
                client.sendall(b"10 20 15000\n")

                time.sleep(0.15)

                # Проверяем работоспособность сервера
                # во время выполнения длительной задачи.
                self.assertEqual(
                    request(b"5 6 0\n"),
                    b"RESULT 30\n"
                )

                self.assert_shutdown(
                    process, log_path, signal.SIGINT
                )

                self.assert_connection_closed(client)

    # Цель: проверить отмену ожидающих и выполняемых
    # задач при завершении сервера.
    def test_shutdown_queued_tasks(self):
        with running_server() as (process, log_path):
            with ExitStack() as stack:
                workers = [
                    stack.enter_context(connect())
                    for _ in range(3)
                ]

                # Занимаем все рабочие потоки.
                for client in workers:
                    client.sendall(b"10 20 15000\n")

                time.sleep(0.15)

                # Добавляем задачу в очередь.
                queued_client = stack.enter_context(connect())

                reader = stack.enter_context(
                    queued_client.makefile("rb")
                )

                queued_client.sendall(b"7 8 15000\n")

                self.assertEqual(
                    reader.readline(),
                    b"QUEUE 1\n"
                )

                self.assert_shutdown(
                    process, log_path, signal.SIGTERM
                )

                for client in workers:
                    self.assert_connection_closed(client)

                self.assertEqual(reader.read(), b"")

    # Цель: проверить возможность многократного
    # запуска и корректного завершения сервера.
    def test_server_restart(self):
        for _ in range(3):
            with running_server() as (process, log_path):
                self.assertEqual(
                    request(b"10 20 0\n"),
                    b"RESULT 200\n"
                )

                self.assert_shutdown(
                    process, log_path, signal.SIGTERM
                )


class ServerCommandLineTests(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        stop_existing_server()

    def assert_worker_count(self, process, log_path, expected):
        logs = log_path.read_text(errors="replace")

        self.assertIn(
            f"Total workers: {expected}\n",
            logs
        )

        proc_path = Path(f"/proc/{process.pid}")
        thread_count = len(list((proc_path / "task").iterdir()))

        # GCC ThreadSanitizer создаёт дополнительный служебный поток.
        # Определяем наличие динамической libtsan по картам памяти процесса.
        maps = (proc_path / "maps").read_text(errors="replace")
        tsan_active = re.search(
            r"/libtsan\.so(?:\.\d+)*(?: \(deleted\))?$",
            maps,
            re.MULTILINE
        ) is not None

        expected_total = expected + 1 + int(tsan_active)
        self.assertEqual(
            thread_count,
            expected_total,
            f"workers={expected}, TSan={tsan_active}: {thread_count} threads"
        )


    # Цель: проверить количество рабочих потоков
    # при запуске сервера без аргументов.
    def test_default_worker_count(self):
        with running_server(None) as (process, log_path):
            self.assert_worker_count(process, log_path, 3)

            self.assertEqual(
                request(b"10 20 0\n"),
                b"RESULT 200\n"
            )

    # Цель: проверить создание заданного количества
    # рабочих потоков, включая граничные значения.
    def test_valid_worker_counts(self):
        for worker_count in (1, 3, 10, 100):
            with self.subTest(worker_count=worker_count):
                with running_server(worker_count) as (process, log_path):

                    self.assert_worker_count(
                        process, log_path, worker_count
                    )

                    self.assertEqual(
                        request(b"10 20 0\n"),
                        b"RESULT 200\n"
                    )

    # Цель: проверить отклонение недопустимых
    # аргументов командной строки.
    def test_invalid_worker_counts(self):
        invalid_arguments = [
            ["0"],
            ["-1"],
            ["101"],
            ["abc"],
            ["5abc"],
            ["2.5"],
            [""],
            ["99999999999999999999"],
            ["3", "5"]
        ]

        for arguments in invalid_arguments:
            with self.subTest(arguments=arguments):
                result = subprocess.run(
                    [str(SERVER_PATH), *arguments],
                    capture_output=True,
                    text=True,
                    timeout=3.0
                )

                logs = result.stdout + result.stderr

                self.assertEqual(
                    result.returncode, 1, logs
                )

                self.assertNotIn("Total workers:", logs)
                self.assertNotIn("Server is listening...", logs)

    # Цель: проверить формирование очереди при различном
    # количестве рабочих потоков.
    def test_queue_with_different_worker_counts(self):
        for worker_count in (1, 3, 10):
            with self.subTest(worker_count=worker_count):
                with running_server(worker_count):
                    with ExitStack() as stack:

                        workers = [
                            stack.enter_context(connect())
                            for _ in range(worker_count)
                        ]

                        for client in workers:
                            client.settimeout(6.0)
                            client.sendall(b"10 20 2000\n")

                        time.sleep(0.15)

                        queued_client = stack.enter_context(connect())
                        queued_client.settimeout(6.0)

                        reader = stack.enter_context(
                            queued_client.makefile("rb")
                        )

                        queued_client.sendall(b"7 8 100\n")

                        self.assertEqual(
                            reader.readline(),
                            b"QUEUE 1\n"
                        )

                        for client in workers:
                            self.assertEqual(
                                receive_all(client),
                                b"RESULT 200\n"
                            )

                        self.assertEqual(
                            reader.readline(),
                            b"RESULT 56\n"
                        )

                        self.assertEqual(reader.read(), b"")




if __name__ == "__main__":
    runner = unittest.TextTestRunner(
        verbosity=0,
        resultclass=TimestampTestResult
    )

    unittest.main(testRunner=runner)