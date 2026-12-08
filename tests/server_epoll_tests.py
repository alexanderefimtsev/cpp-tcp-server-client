import socket
import time
import unittest

from contextlib import ExitStack

from server_fixture import (
    MAX_REQUEST_SIZE,
    connect,
    request,
    receive_all,
    abort_connection,
    running_server,
    stop_existing_server
)

from test_reporter import TimestampTestResult


class ServerEpollTests(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        stop_existing_server()

        stack = ExitStack()
        cls.addClassCleanup(stack.close)
        stack.enter_context(running_server(3))

    def assert_rejected(self, sock):
        try:
            self.assertEqual(receive_all(sock), b"")
        except ConnectionResetError:
            pass

    # Цель: проверить обработку обычного корректного запроса.
    def test_normal_request(self):
        result = request(b"10 20 1000\n")
        self.assertEqual(result, b"RESULT 200\n")

    # Цель: проверить вычисления с отрицательными числами.
    def test_negative_numbers(self):
        result = request(b"-10 20 0\n")
        self.assertEqual(result, b"RESULT -200\n")

    # Цель: проверить корректность умножения на ноль.
    def test_zero(self):
        result = request(b"0 20 0\n")
        self.assertEqual(result, b"RESULT 0\n")

    # Цель: проверить вычисление результата за пределами int32.
    def test_large_result(self):
        result = request(b"2147483647 2 0\n")
        self.assertEqual(result, b"RESULT 4294967294\n")

    # Цель: проверить накопление запроса из нескольких фрагментов.
    def test_fragmented_request(self):
        with connect() as sock:
            parts = [
                b"10 ",
                b"20 ",
                b"1000",
                b"\n"
            ]

            for part in parts:
                sock.sendall(part)
                time.sleep(0.2)

            self.assertEqual(
                receive_all(sock),
                b"RESULT 200\n"
            )

    # Цель: проверить отклонение некорректных запросов.
    def test_invalid_requests(self):
        invalid_requests = [
            b"10 20 -1000\n",
            b"10 20\n",
            b"10 ABC 1000\n",
            b"10 20 1000 ABC\n",
            b"10 20 1000 50\n",
            b"2147483648 2 0\n",
            b"10 20 1000abc\n",
            b"\n"
        ]

        for data in invalid_requests:
            with self.subTest(data=data):
                with connect() as sock:
                    sock.sendall(data)
                    self.assert_rejected(sock)

    # Цель: проверить закрытие соединения с неполным запросом.
    def test_incomplete_request(self):
        with connect() as sock:
            sock.sendall(b"10 20 ")
            sock.shutdown(socket.SHUT_WR)

            self.assert_rejected(sock)

    # Цель: проверить отправку ответа после Half-Close клиента.
    def test_half_close(self):
        with connect() as sock:
            sock.sendall(b"10 20 0\n")
            sock.shutdown(socket.SHUT_WR)

            self.assertEqual(
                receive_all(sock),
                b"RESULT 200\n"
            )

    # Цель: проверить запрос максимально допустимого размера.
    def test_max_request_size(self):
        data = b"10 20 0"
        data = data.ljust(MAX_REQUEST_SIZE, b" ")

        self.assertEqual(len(data), MAX_REQUEST_SIZE)

        result = request(data + b"\n")
        self.assertEqual(result, b"RESULT 200\n")

    # Цель: проверить отклонение запроса размером 1025 байт.
    def test_oversized_request(self):
        data = b"10 20 0"
        data = data.ljust(MAX_REQUEST_SIZE + 1, b" ")

        with connect() as sock:
            sock.sendall(data + b"\n")
            self.assert_rejected(sock)

    # Цель: проверить отклонение слишком длинного незавершённого запроса.
    def test_oversized_without_newline(self):
        with connect() as sock:
            sock.sendall(b" " * (MAX_REQUEST_SIZE + 1))

            self.assert_rejected(sock)

    # Цель: убедиться, что бездействующий клиент не блокирует Event Loop.
    def test_idle_client(self):
        with connect() as idle_client:
            time.sleep(0.2)

            result = request(b"10 20 0\n")

            self.assertEqual(result, b"RESULT 200\n")

    # Цель: убедиться, что неполный запрос не мешает другим клиентам.
    def test_slow_client(self):
        with connect() as slow_client:
            slow_client.sendall(b"10 ")
            time.sleep(0.2)

            result = request(b"5 6 0\n")
            self.assertEqual(result, b"RESULT 30\n")

            slow_client.sendall(b"20 0\n")

            self.assertEqual(
                receive_all(slow_client),
                b"RESULT 200\n"
            )

    # Цель: проверить стабильность при повторном использовании дескрипторов.
    def test_multiple_requests(self):
        for i in range(1, 101):
            with self.subTest(i=i):
                data = f"{i} 2 0\n".encode()
                expected = f"RESULT {i * 2}\n".encode()

                self.assertEqual(
                    request(data),
                    expected
                )

    # Цель: проверить соблюдение заданной задержки вычисления.
    def test_processing_delay(self):
        started = time.monotonic()

        result = request(b"10 20 1000\n")

        elapsed = time.monotonic() - started

        self.assertEqual(result, b"RESULT 200\n")
        self.assertGreaterEqual(elapsed, 1.0)

    # Цель: проверить одновременное выполнение задач тремя рабочими потоками.
    def test_parallel_workers(self):
        with ExitStack() as stack:
            clients = [
                stack.enter_context(connect())
                for _ in range(3)
            ]

            started = time.monotonic()

            for client in clients:
                client.sendall(b"10 20 1200\n")

            for client in clients:
                self.assertEqual(
                    receive_all(client),
                    b"RESULT 200\n"
                )

            elapsed = time.monotonic() - started

            self.assertLess(elapsed, 2.7)

    # Цель: проверить позиции в очереди и порядок сообщений QUEUE и RESULT.
    def test_queue_positions(self):
        with ExitStack() as stack:
            workers = [
                stack.enter_context(connect())
                for _ in range(3)
            ]

            # Занимаем все рабочие потоки.
            for client in workers:
                client.sendall(b"10 20 2000\n")

            time.sleep(0.15)

            # Первая задача в очереди.
            client1 = stack.enter_context(connect())
            reader1 = stack.enter_context(
                client1.makefile("rb")
            )

            client1.sendall(b"7 8 100\n")

            self.assertEqual(
                reader1.readline(),
                b"QUEUE 1\n"
            )

            # Вторая задача в очереди.
            client2 = stack.enter_context(connect())
            reader2 = stack.enter_context(
                client2.makefile("rb")
            )

            client2.sendall(b"9 10 100\n")

            self.assertEqual(
                reader2.readline(),
                b"QUEUE 2\n"
            )

            # Проверяем результаты первых трёх задач.
            for client in workers:
                self.assertEqual(
                    receive_all(client),
                    b"RESULT 200\n"
                )

            # Проверяем результаты задач из очереди.
            self.assertEqual(
                reader1.readline(),
                b"RESULT 56\n"
            )

            self.assertEqual(
                reader2.readline(),
                b"RESULT 90\n"
            )

            # После RESULT сервер должен закрыть соединения.
            self.assertEqual(reader1.read(), b"")
            self.assertEqual(reader2.read(), b"")

    # Цель: убедиться, что длительное вычисление не блокирует обработку других клиентов.
    def test_event_loop_not_blocked(self):
        with connect() as slow_client:
            slow_client.sendall(b"10 20 2000\n")

            time.sleep(0.1)

            started = time.monotonic()

            result = request(b"5 6 0\n")

            elapsed = time.monotonic() - started

            self.assertEqual(result, b"RESULT 30\n")
            self.assertLess(elapsed, 1.0)

            self.assertEqual(
                receive_all(slow_client),
                b"RESULT 200\n"
            )


    # Цель: проверить удаление отменённой задачи из очереди
    # и корректность позиции следующей задачи.
    def test_cancel_queued_task(self):
        with ExitStack() as stack:
            workers = [
                stack.enter_context(connect())
                for _ in range(3)
            ]

            # Занимаем все рабочие потоки.
            for client in workers:
                client.sendall(b"10 20 2000\n")

            time.sleep(0.1)

            cancelled_client = stack.enter_context(connect())
            cancelled_client.sendall(b"7 8 4000\n")

            self.assertEqual(
                cancelled_client.recv(1024),
                b"QUEUE 1\n"
            )

            # Принудительно разрываем соединение.
            abort_connection(cancelled_client)

            time.sleep(0.1)

            # Отправляем следующую задачу.
            next_client = stack.enter_context(connect())
            next_client.sendall(b"9 10 100\n")

            reader = stack.enter_context(
                next_client.makefile("rb")
            )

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
                b"RESULT 90\n"
            )

            self.assertEqual(reader.read(), b"")

    # Цель: проверить досрочное освобождение рабочего потока
    # при отмене выполняемой задачи.
    def test_cancel_active_task(self):
        with ExitStack() as stack:
            workers = [
                stack.enter_context(connect())
                for _ in range(3)
            ]

            for client in workers:
                client.sendall(b"10 20 2500\n")

            time.sleep(0.1)

            next_client = stack.enter_context(connect())
            next_client.sendall(b"7 8 100\n")

            reader = stack.enter_context(
                next_client.makefile("rb")
            )

            self.assertEqual(
                reader.readline(),
                b"QUEUE 1\n"
            )

            time.sleep(0.1)

            started = time.monotonic()

            # Отменяем одну из выполняемых задач.
            abort_connection(workers[0])

            self.assertEqual(
                reader.readline(),
                b"RESULT 56\n"
            )

            elapsed = time.monotonic() - started

            # Не должны ждать окончания исходной задержки.
            self.assertLess(elapsed, 1.5)

            self.assertEqual(reader.read(), b"")

            # Остальные задачи не должны быть отменены.
            for client in workers[1:]:
                self.assertEqual(
                    receive_all(client),
                    b"RESULT 200\n"
                )

    # Цель: убедиться, что Half-Close не приводит
    # к отмене выполняемой задачи.
    def test_half_close_with_delay(self):
        with connect() as client:
            client.sendall(b"10 20 1000\n")

            client.shutdown(socket.SHUT_WR)

            self.assertEqual(
                receive_all(client),
                b"RESULT 200\n"
            )

    # Цель: проверить закрытие неактивного соединения
    # по истечении тайм-аута получения запроса.
    def test_idle_client_timeout(self):
        with connect() as client:
            client.settimeout(6.0)

            started = time.monotonic()

            result = receive_all(client)

            elapsed = time.monotonic() - started

            self.assertEqual(result, b"")
            self.assertGreaterEqual(elapsed, 2.8)
            self.assertLess(elapsed, 4.5)

    # Цель: проверить, что получение фрагментов запроса
    # не продлевает абсолютный тайм-аут.
    def test_absolute_read_timeout(self):
        with connect() as client:
            client.settimeout(6.0)

            started = time.monotonic()

            client.sendall(b"10 ")

            time.sleep(1.0)
            client.sendall(b"20 ")

            time.sleep(1.0)
            client.sendall(b"100")

            result = receive_all(client)

            elapsed = time.monotonic() - started

            self.assertEqual(result, b"")
            self.assertGreaterEqual(elapsed, 2.8)
            self.assertLess(elapsed, 4.5)

    # Цель: проверить обработку тайм-аутов
    # при регулярном поступлении запросов от других клиентов.
    def test_timeout_under_activity(self):
        with connect() as idle_client:
            idle_client.settimeout(6.0)

            started = time.monotonic()

            while time.monotonic() - started < 3.4:
                self.assertEqual(
                    request(b"5 6 0\n"),
                    b"RESULT 30\n"
                )

                time.sleep(0.02)

            result = receive_all(idle_client)

            elapsed = time.monotonic() - started

            self.assertEqual(result, b"")
            self.assertLess(elapsed, 4.5)

    # Цель: убедиться, что тайм-аут чтения
    # не прерывает выполнение принятой задачи.
    def test_long_processing_delay(self):
        with connect() as client:
            client.settimeout(6.0)

            started = time.monotonic()

            client.sendall(b"10 20 4000\n")

            result = receive_all(client)

            elapsed = time.monotonic() - started

            self.assertEqual(result, b"RESULT 200\n")
            self.assertGreaterEqual(elapsed, 4.0)

if __name__ == "__main__":
    runner = unittest.TextTestRunner(
        verbosity=0,
        resultclass=TimestampTestResult
    )

    unittest.main(testRunner=runner)