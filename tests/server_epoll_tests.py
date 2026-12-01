import socket
import time
import unittest


HOST = "127.0.0.1"
PORT = 8080
TIMEOUT = 3
MAX_REQUEST_SIZE = 1024


def connect():
    return socket.create_connection(
        (HOST, PORT),
        timeout=TIMEOUT
    )


def receive_all(sock):
    result = bytearray()

    while True:
        data = sock.recv(4096)

        if not data:
            break

        result.extend(data)

    return bytes(result)


def request(data):
    with connect() as sock:
        sock.sendall(data)
        return receive_all(sock)


class ServerEpollTests(unittest.TestCase):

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


if __name__ == "__main__":
    unittest.main(verbosity=2)