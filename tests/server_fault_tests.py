#!/usr/bin/env python3
"""Изолированные Fault Injection тесты. Рабочие исходники не изменяются."""
import argparse
import os
import pathlib
import shutil
import socket
import subprocess
import tempfile
import time
import unittest
import re

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
HOST = "127.0.0.1"


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError(f"Expected exactly one injection point: {old!r}")
    return text.replace(old, new, 1)


def instrument(path):
    text = '#include "fault_hooks.hpp"\n' + path.read_text()
    text = replace_once(text, 'workers_.emplace_back(&WorkerPool::Worker, this);',
                        'fi::before_create();\nworkers_.emplace_back(&WorkerPool::Worker, this);')
    text = replace_once(text, 'TaskResult result{task.connection_id,',
                        'fi::before_compute(task.connection_id);\nTaskResult result{task.connection_id,')
    text = replace_once(text, 'write(event_fd_.get(), &value, sizeof(value))',
                        'fi::write_notification(event_fd_.get(), &value, sizeof(value))')
    text, n = re.subn(r'(NotifyEventLoop\(\);\s+cv_\.notify_all\(\);\s+cancel_cv_\.notify_all\(\);)',
                      r'\1\nfi::after_catch();', text)
    if n != 1:
        raise RuntimeError('Expected exactly one catch notification injection point')
    path.write_text(text)


class FaultTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(prefix="socket-fault-")
        cls.addClassCleanup(tmp.cleanup)
        cls.work = pathlib.Path(tmp.name)
        for name in ("Socket", "Reactor", "Utility"):
            shutil.copytree(ROOT / name, cls.work / name)
        shutil.copy2(ROOT / "CMakeLists.txt", cls.work)
        shutil.copy2(HERE / "fault_hooks.hpp", cls.work / "Socket/src")
        pool = cls.work / "Socket/src/WorkerPool.cpp"
        instrument(pool)
        # Отдельный локальный порт и синхронизация аварии с входом в epoll_wait.
        with socket.socket() as probe:
            probe.bind((HOST, 0))
            cls.port = probe.getsockname()[1]
        tcp = cls.work / "Socket/src/TcpServer.cpp"
        text = replace_once(tcp.read_text(), "htons(SERVER_PORT)", f"htons({cls.port})")
        text = replace_once(text, "server_addr.sin_addr.s_addr = INADDR_ANY;",
                            "server_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);")
        tcp.write_text(text)
        loop = cls.work / "Socket/src/EventLoop.cpp"
        text = '#include "fault_hooks.hpp"\n' + loop.read_text()
        text = replace_once(text, "int nfds = poller_.Wait(events, MAX_EVENTS, timeout);",
                            "fi::before_wait();\nint nfds = poller_.Wait(events, MAX_EVENTS, timeout);")
        text = replace_once(text, "std::size_t position = worker_pool_.Submit(task);",
                            "std::size_t position = worker_pool_.Submit(task);\nfi::after_submit();")
        loop.write_text(text)
        # Обе временные цели собираются CMake с теми же флагами, что и основной проект.
        shutil.copy2(HERE / "worker_pool_fault_tests.cpp", cls.work)
        with (cls.work / "CMakeLists.txt").open("a") as cmake:
            cmake.write("""
add_executable(worker_pool_fault_tests
    worker_pool_fault_tests.cpp Socket/src/WorkerPool.cpp)
target_include_directories(worker_pool_fault_tests PRIVATE
    Socket/include Socket/src Reactor/include Utility/include)
target_compile_options(worker_pool_fault_tests PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(worker_pool_fault_tests PRIVATE Threads::Threads)
""")
        build = cls.work / "build"
        print(f"Fault Injection CXX flags: {OPTIONS.cxx_flags or '(default)'}", flush=True)
        print(f"Fault Injection linker flags: {OPTIONS.linker_flags or '(default)'}", flush=True)
        configure = ["cmake", "-S", str(cls.work), "-B", str(build),
                     "-DBUILD_TESTING=OFF", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                     f"-DCMAKE_BUILD_TYPE={OPTIONS.build_type}",
                     f"-DCMAKE_CXX_FLAGS={OPTIONS.cxx_flags}",
                     f"-DCMAKE_EXE_LINKER_FLAGS={OPTIONS.linker_flags}"]
        if OPTIONS.cxx:
            configure.append(f"-DCMAKE_CXX_COMPILER={OPTIONS.cxx}")
        subprocess.run(configure, check=True, timeout=90)
        subprocess.run(["cmake", "--build", str(build), "--target", "socket_epoll",
                        "worker_pool_fault_tests", "-j", "2"], check=True, timeout=180)
        cls.unit = build / "worker_pool_fault_tests"
        cls.server = build / "socket_epoll"

    def unit_case(self, name):
        env = os.environ.copy()
        env.pop("SOCKET_FAULT_MODE", None)
        p = subprocess.run([str(self.unit), name], env=env, capture_output=True, text=True, timeout=10)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    def test_zero_workers(self):
        # Цель: конструктор отвергает нулевое количество потоков.
        self.unit_case("zero")

    def test_create_first(self):
        # Цель: имитация отказа перед созданием первого потока, проверка FD и потоков.
        self.unit_case("create_first")

    def test_create_third(self):
        # Цель: имитация отказа перед созданием третьего потока, join первых двух.
        self.unit_case("create_third")

    def test_first_error(self):
        # Цель: сохранение первого исключения при двух отказах, отказ Submit.
        self.unit_case("first_error")

    def test_cancel_compute(self):
        # Цель: отмена во время вычисления и успешная обработка следующей задачи.
        self.unit_case("cancel_compute")

    def server_case(self, mode, expected):
        # Не останавливаем чужой сервер: тесту нужен свободный порт.
        with socket.socket() as probe:
            probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            probe.bind((HOST, self.port))
        env = os.environ.copy()
        env["SOCKET_FAULT_MODE"] = mode
        log = self.work / (mode + ".log")
        with log.open("wb") as output:
            process = subprocess.Popen(["stdbuf", "-oL", "-eL", str(self.server), "3"],
                                       env=env, stdout=output, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + 5
                while b"Server is listening" not in log.read_bytes():
                    if process.poll() is not None or time.monotonic() >= deadline:
                        self.fail("server did not start:\n" + log.read_text(errors="replace"))
                    time.sleep(.02)
                with socket.create_connection((HOST, self.port), timeout=2) as client:
                    start = time.monotonic()
                    client.sendall(b"6 7 0\n")
                    code = process.wait(timeout=4)
                    elapsed = time.monotonic() - start
                    self.assertEqual(code, 1, log.read_text(errors="replace"))
                    self.assertIn(expected, log.read_text(errors="replace"))
                    client.settimeout(1)
                    try:
                        self.assertEqual(client.recv(1024), b"", "unexpected result after fault")
                    except ConnectionResetError:
                        pass
                    if mode in ("notify_failure", "worker_fallback"):
                        # Резервный тайм-аут 1 с + запас планировщика.
                        self.assertGreater(elapsed, 0.5, "fallback wait was bypassed")
                        self.assertLess(elapsed, 2.5)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=3)

    def test_worker_standard_exception(self):
        # Цель: std::exception проходит Worker -> EventLoop -> main, exit 1.
        self.server_case("worker_std", "Fatal error: FI worker computation")

    def test_worker_unknown_exception(self):
        # Цель: исключение произвольного типа доходит до catch (...) в main.
        self.server_case("worker_unknown", "Fatal error: unknown exception")

    def test_notify_failure(self):
        # Цель: отказ записи EIO при публикации результата вызывает fail-stop.
        self.server_case("notify_failure", "Fatal error: NotifyEventLoop()")

    def test_worker_fallback(self):
        # Цель: исключение вычисления при отказе всех уведомлений обнаруживается по тайм-ауту.
        self.server_case("worker_fallback", "Fatal error: FI worker computation")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--cxx", default="")
    parser.add_argument("--build-type", default="Debug")
    parser.add_argument("--cxx-flags", default="")
    parser.add_argument("--linker-flags", default="")
    OPTIONS, remaining = parser.parse_known_args()
    unittest.main(argv=[__file__, *remaining], verbosity=2)
