import socket
import unittest
import time
import struct
import subprocess

from test_reporter import TimestampTestResult
from server_fixture import (
    running_server,
    SERVER_PATH,
    HOST,
    PORT
)


class ServerTests(unittest.TestCase):
    # Настраивает сокет таким образом, чтобы при его закрытии 
    # произошёл принудительный разрыв TCP-соединения с отправкой RST.
    def enable_reset_on_close(self, client):

        client.setsockopt(
            socket.SOL_SOCKET,
            socket.SO_LINGER,
            struct.pack("ii", 1, 0)
        )

    # Ожидает появления определённого сообщения в журнале сервера.
    def wait_for_log(self, log_path, message, timeout=5):

        deadline = time.monotonic() + timeout

        while True:
            log = log_path.read_text()

            if message in log:
                return log

            if time.monotonic() >= deadline:
                self.fail(
                    f"Log message not found: {message}"
                )

            time.sleep(0.05)

    ##### UNIT TESTS
    # 0. обычное подключение клиента и получение результата вычисления.
    def test_normal_request(self):

        with running_server(worker_count=1):

            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client:

                client.sendall(b"10 20 0\n")

                with client.makefile("rb") as response:
                    result = response.read()

                self.assertEqual(
                    result,
                    b"RESULT 200\n"
                )

    # 1. test_partial_request — фрагментированный запрос
    # TCP является потоковым протоколом (Stream-oriented Protocol). 
    # Один запрос клиента может быть получен сервером за несколько вызовов recv().
    def test_partial_request(self):

        with running_server(worker_count=1):
            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client:

                client.sendall(b"10 2")
                time.sleep(0.2)

                client.sendall(b"0 0")
                time.sleep(0.2)

                client.sendall(b"\n")

                with client.makefile("rb") as response:
                    result = response.read()

                self.assertEqual(result, b"RESULT 200\n")

    # 2. test_oversized_request — превышение допустимого размера
    # Мы установили максимальный размер запроса MAX_REQUEST_SIZE = 1024.
    # Проверим, что сервер отклоняет запрос размером 1025 байт без учёта разделителя \n.
    def test_oversized_request(self):

        with running_server(worker_count=1):
            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client:

                request = b"1" * 1025 + b"\n"
                client.sendall(request)

                try:
                    with client.makefile("rb") as response:
                        result = response.read()

                except ConnectionResetError:
                    result = b""

                self.assertEqual(result, b"")

    # 3. test_incomplete_request — незавершённый запрос
    # Отправим корректные параметры, но без завершающего символа \n.
    def test_incomplete_request(self):

        with running_server(worker_count=1):
            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client:

                client.sendall(b"10 20 0")
                client.shutdown(socket.SHUT_WR)

                with client.makefile("rb") as response:
                    result = response.read()

                self.assertEqual(result, b"")

    # 4. test_request_size_boundary — проверка граничного значения
    # Это ещё один важный профессиональный метод тестирования — Boundary Value Analysis (BVA), анализ граничных значений.
    # Проверим, что корректный запрос размером ровно 1024 байта принимается сервером.
    def test_request_size_boundary(self):

        with running_server(worker_count=1):
            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client:

                request = b"10 20 0"
                request = request.ljust(1024, b" ")

                self.assertEqual(len(request), 1024)

                client.sendall(request + b"\n")

                with client.makefile("rb") as response:
                    result = response.read()

                self.assertEqual(result, b"RESULT 200\n")

    # 5. test_multiple_clients — параллельное выполнение
    # Запускаем сервер с двумя рабочими потоками и отправляем два задания, каждое из которых выполняется две секунды.
    def test_multiple_clients(self):

        with running_server(worker_count=2):

            with (
                socket.create_connection(
                    (HOST, PORT), timeout=6
                ) as client1,

                socket.create_connection(
                    (HOST, PORT), timeout=6
                ) as client2
            ):

                start = time.monotonic()

                client1.sendall(b"10 20 2000\n")
                client2.sendall(b"30 40 2000\n")

                with client1.makefile("rb") as response:
                    result1 = response.read()

                with client2.makefile("rb") as response:
                    result2 = response.read()

                elapsed = time.monotonic() - start

                self.assertEqual(result1, b"RESULT 200\n")
                self.assertEqual(result2, b"RESULT 1200\n")

                self.assertLess(elapsed, 3.6)

    # 6. test_queue_position — позиции в очереди и FIFO
    # Запускаем сервер с одним рабочим потоком и подключаем три клиента.
    # Первый клиент занимает рабочий поток на три секунды. Второй и третий должны попасть в очередь.                
    def test_queue_position(self):

        with running_server(worker_count=1) as log_path:

            with (
                socket.create_connection(
                    (HOST, PORT), timeout=6
                ) as client1,

                socket.create_connection(
                    (HOST, PORT), timeout=6
                ) as client2,

                socket.create_connection(
                    (HOST, PORT), timeout=6
                ) as client3,

                client1.makefile("rb") as response1,
                client2.makefile("rb") as response2,
                client3.makefile("rb") as response3
            ):

                client1.sendall(b"10 20 3000\n")

                client2.sendall(b"30 40 0\n")

                self.assertEqual(
                    response2.readline(),
                    b"QUEUE 1\n"
                )

                client3.sendall(b"50 60 0\n")

                self.assertEqual(
                    response3.readline(),
                    b"QUEUE 2\n"
                )

                self.assertEqual(
                    response1.read(),
                    b"RESULT 200\n"
                )

                self.assertEqual(
                    response2.read(),
                    b"RESULT 1200\n"
                )

                self.assertEqual(
                    response3.read(),
                    b"RESULT 3000\n"
                )

            log = log_path.read_text()

            position1 = log.index("10*20=200")
            position2 = log.index("30*40=1200")
            position3 = log.index("50*60=3000")

            self.assertLess(position1, position2)
            self.assertLess(position2, position3)

    # 7. test_half_close
    # Клиент отправляет запрос, закрывает направление записи, но продолжает ожидать результат.
    def test_half_close(self):

        with running_server(worker_count=1):

            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client:

                client.sendall(b"10 20 200\n")
                client.shutdown(socket.SHUT_WR)

                with client.makefile("rb") as response:
                    result = response.read()

                self.assertEqual(result, b"RESULT 200\n")    

    # 8. test_rst_during_processing
    # Отправляем задание продолжительностью две секунды и разрываем соединение через 200 миллисекунд.
    def test_rst_during_processing(self):

        with running_server(worker_count=1) as log_path:

            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client:

                client.sendall(b"10 20 2000\n")

                time.sleep(0.2)

                self.enable_reset_on_close(client)

            log = self.wait_for_log(
                log_path,
                "Task cancelled before sending result"
            )

            self.assertIn("Socket failure detected", log)
            self.assertNotIn("Send failed", log)
            self.assertNotIn("10*20=200", log)

    # 9. test_rst_in_queue
    # Запускаем сервер с одним рабочим потоком. Первый клиент занимает поток, 
    # второй получает позицию в очереди и разрывает соединение.
    def test_rst_in_queue(self):

        with running_server(worker_count=1) as log_path:

            with socket.create_connection(
                (HOST, PORT), timeout=5
            ) as client1:

                client1.sendall(b"10 20 2000\n")

                with socket.create_connection(
                    (HOST, PORT), timeout=5
                ) as client2:

                    client2.sendall(b"30 40 5000\n")

                    with client2.makefile("rb") as response2:

                        self.assertEqual(
                            response2.readline(),
                            b"QUEUE 1\n"
                        )

                    self.enable_reset_on_close(client2)

                with client1.makefile("rb") as response1:

                    self.assertEqual(
                        response1.read(),
                        b"RESULT 200\n"
                    )

                log = self.wait_for_log(
                    log_path,
                    "Task cancelled before processing",
                    timeout=3
                )

                self.assertIn("Socket failure detected", log)
                self.assertNotIn("30*40=1200", log)
                self.assertNotIn("Send failed", log)    

    # 10. test_server_survives_disconnect
    # Проверим, что после принудительного разрыва соединения 
    # сервер продолжает работать и способен обработать новый запрос.
    def test_server_survives_disconnect(self):

        with running_server(worker_count=1) as log_path:

            with socket.create_connection(
                (HOST, PORT), timeout=5
            ) as client1:

                client1.sendall(b"10 20 1500\n")

                time.sleep(0.2)

                self.enable_reset_on_close(client1)

            self.wait_for_log(
                log_path,
                "Task cancelled"
            )

            with socket.create_connection(
                (HOST, PORT), timeout=5
            ) as client2:

                client2.sendall(b"30 40 0\n")

                with client2.makefile("rb") as response:
                    result = response.read()

                self.assertIn(
                    result,
                    (
                        b"RESULT 1200\n",
                        b"QUEUE 1\nRESULT 1200\n"
                    )
                )

    # 11. проверка немедленного повторного запуска сервера на том же порту с использованием SO_REUSEADDR.
    # Тест трижды запускает и останавливает сервер на одном и том же порту без дополнительной задержки между запусками.
    def test_server_restart(self):

        for first, second in [(10, 20), (30, 40), (50, 60)]:

            with self.subTest(first=first, second=second):

                with running_server(worker_count=1):

                    with socket.create_connection(
                        (HOST, PORT), timeout=3
                    ) as client:

                        request = f"{first} {second} 0\n"
                        client.sendall(request.encode())

                        with client.makefile("rb") as response:
                            result = response.read()

                        expected = f"RESULT {first * second}\n"

                        self.assertEqual(result, expected.encode())

    # 12. проверка обработки некорректных аргументов командной строки.
    def test_invalid_worker_count(self):

        invalid_arguments = [
            ["0"],
            ["-1"],
            ["101"],
            ["abc"],
            ["3abc"],
            [""],
            ["2.5"],
            ["99999999999999999999"],
            ["3", "5"]
        ]

        for args in invalid_arguments:

            with self.subTest(args=args):

                process = subprocess.run(
                    [str(SERVER_PATH), *args],
                    capture_output=True,
                    text=True,
                    timeout=5
                )

                self.assertGreater(
                    process.returncode,
                    0,
                    msg=(
                        f"Invalid arguments: {args}\n"
                        f"Output: {process.stdout}\n"
                        f"Errors: {process.stderr}"
                    )
                )

    #13. Досрочное освобождение рабочего потока при RST
    # Запускаем сервер с одним рабочим потоком.
    # Первый клиент отправляет задание продолжительностью 5 секунд. 
    # Второй клиент отправляет задание без задержки и получает QUEUE 1. Затем первый клиент разрывает соединение.
    # Второй клиент должен получить результат, не дожидаясь окончания первоначальных пяти секунд.
    # Измеряем время не с момента отправки первого запроса, а непосредственно перед принудительным разрывом соединения.
    # Проверяем не просто обнаружение RST, а способность рабочего потока приступить к следующему заданию.
    # Предел в 2,5 секунды выбран с запасом, чтобы снизить вероятность ложного падения теста при нагрузке на операционную систему.    
    def test_early_worker_release(self):

        with running_server(worker_count=1) as log_path:

            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client1:

                client1.sendall(b"10 20 5000\n")

                with socket.create_connection(
                    (HOST, PORT), timeout=3
                ) as client2:

                    client2.sendall(b"30 40 0\n")

                    with client2.makefile("rb") as response:

                        self.assertEqual(
                            response.readline(),
                            b"QUEUE 1\n"
                        )

                        time.sleep(0.2)

                        self.enable_reset_on_close(client1)

                        start = time.monotonic()

                        client1.close()

                        result = response.read()

                        elapsed = time.monotonic() - start

                        self.assertEqual(
                            result, b"RESULT 1200\n"
                        )

                        self.assertLess(elapsed, 2.5)

            log = log_path.read_text()

            self.assertIn(
                "Task cancelled before sending result",
                log
            )

            self.assertNotIn("10*20=200", log)

    # 14. Соблюдение заданной продолжительности обработки
    # проверим противоположную ситуацию.
    # При отсутствии ошибок сокета функция HasSocketFailure() должна выдерживать заданный интервал ожидания. Мы не должны случайно сократить время обработки из-за неправильно настроенных событий poll().
    # Проверим два сценария внутри одного тестового метода:
    #   - Обычное соединение.
    #   - Half-close.
    def test_processing_timeout(self):

        for half_close in (False, True):

            with self.subTest(half_close=half_close):

                with running_server(worker_count=1):

                    with socket.create_connection(
                        (HOST, PORT), timeout=3
                    ) as client:

                        start = time.monotonic()

                        client.sendall(b"10 20 1000\n")

                        if half_close:
                            client.shutdown(socket.SHUT_WR)

                        with client.makefile("rb") as response:
                            result = response.read()

                        elapsed = time.monotonic() - start

                        self.assertEqual(
                            result, b"RESULT 200\n"
                        )

                        self.assertGreaterEqual(elapsed, 1.0)


    # 15. проверить, что сервер закрывает соединение, если клиент подключился, но не отправил ни одного байта.
    def test_idle_client_timeout(self):

        with running_server(worker_count=1) as log_path:

            with socket.create_connection(
                (HOST, PORT), timeout=5
            ) as client:

                start = time.monotonic()

                result = client.recv(1024)

                elapsed = time.monotonic() - start

                self.assertEqual(result, b"")
                self.assertGreaterEqual(elapsed, 2.9)
                self.assertLess(elapsed, 4.5)

            log = log_path.read_text()

            self.assertIn("Request receive timeout", log)

    #16. Цель: убедиться, что получение очередного фрагмента данных не приводит к сбросу общего тайм-аута.
    def test_slow_request_timeout(self):

        with running_server(worker_count=1) as log_path:

            with socket.create_connection(
                (HOST, PORT), timeout=5
            ) as client:

                start = time.monotonic()

                client.sendall(b"10 ")

                time.sleep(1)

                client.sendall(b"20 ")

                time.sleep(1)

                client.sendall(b"0")

                result = client.recv(1024)

                elapsed = time.monotonic() - start

                self.assertEqual(result, b"")
                self.assertGreaterEqual(elapsed, 2.9)
                self.assertLess(elapsed, 4.5)

            log = log_path.read_text()

            self.assertIn("Request receive timeout", log)
            self.assertNotIn("10*20=200", log)

    #17. Цель: проверить, что после истечения тайм-аута одного клиента сервер продолжает нормально обслуживать другие соединения.
    def test_server_survives_receive_timeout(self):

        with running_server(worker_count=1) as log_path:

            with socket.create_connection(
                (HOST, PORT), timeout=5
            ) as client1:

                client1.sendall(b"10 ")

                result = client1.recv(1024)

                self.assertEqual(result, b"")

            with socket.create_connection(
                (HOST, PORT), timeout=3
            ) as client2:

                client2.sendall(b"30 40 0\n")

                with client2.makefile("rb") as response:

                    self.assertEqual(
                        response.read(),
                        b"RESULT 1200\n"
                    )

            log = log_path.read_text()

            self.assertIn("Request receive timeout", log)
            
if __name__ == "__main__":
    runner = unittest.TextTestRunner(
        verbosity=0,
        resultclass=TimestampTestResult
    )

    unittest.main(testRunner=runner)