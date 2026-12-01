import unittest
import time

from datetime import datetime


class TimestampTestResult(unittest.TextTestResult):

    RESET  = "\033[0m"
    GRAY   = "\033[90m"
    RED    = "\033[91m"
    GREEN  = "\033[92m"
    YELLOW = "\033[93m"
    CYAN   = "\033[96m"
    BOLD   = "\033[1m"

    def get_counts(self):
        return {
            "ERROR": len(self.errors),
            "FAIL": len(self.failures),
            "XPASS": len(self.unexpectedSuccesses),
            "XFAIL": len(self.expectedFailures),
            "SKIP": len(self.skipped)
        }

    def startTest(self, test):
        super().startTest(test)

        self.start_time = time.monotonic()

        self.timestamp = datetime.now().strftime(
            "%H:%M:%S.%f"
        )[:-3]

        self.previous_counts = self.get_counts()

    def stopTest(self, test):
        elapsed = time.monotonic() - self.start_time

        name = test.id().split(".")[-1]

        status = "OK"

        for key, count in self.get_counts().items():
            if count > self.previous_counts[key]:
                status = key
                break

        colors = {
            "OK": self.GREEN,
            "FAIL": self.RED,
            "ERROR": self.RED,
            "SKIP": self.YELLOW,
            "XFAIL": self.YELLOW,
            "XPASS": self.RED
        }

        color = colors.get(status, self.RESET)
        self.stream.writeln(
            f"{self.GRAY}[{self.timestamp}]{self.RESET} "
            f"{name:<40} "
            f"{color}{self.BOLD}{status:>7}{self.RESET} "
            f"{self.CYAN}{elapsed:8.3f}s{self.RESET}"
        )

        self.stream.flush()

        super().stopTest(test)