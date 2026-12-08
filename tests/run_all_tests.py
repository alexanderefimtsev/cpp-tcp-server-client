import sys
import unittest

from server_epoll_tests import ServerEpollTests
from server_shutdown_tests import ServerShutdownTests, ServerCommandLineTests
from server_fd_tests import ServerFdTests
from server_stress_tests import ServerStressTests
from test_reporter import TimestampTestResult


def main():
    # Формируем единый набор тестов в явном порядке.
    loader = unittest.TestLoader()
    suite = unittest.TestSuite()

    for test_class in (
        ServerEpollTests,
        ServerShutdownTests,
        ServerCommandLineTests,
        ServerFdTests,
        ServerStressTests,
    ):
        suite.addTests(loader.loadTestsFromTestCase(test_class))

    # Запускаем все тесты с общим итоговым отчётом.
    runner = unittest.TextTestRunner(
        verbosity=0,
        resultclass=TimestampTestResult
    )

    result = runner.run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
