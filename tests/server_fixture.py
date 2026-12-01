import subprocess
import tempfile
import time
import sys

from pathlib import Path
from contextlib import contextmanager


PROJECT_ROOT = Path(__file__).resolve().parents[1]
#SERVER_PATH = PROJECT_ROOT / "build/linux/socket_basic"
SERVER_PATH = PROJECT_ROOT / "build/linux/reactor_epoll"
HOST = "127.0.0.1"
PORT = 8080


@contextmanager
def running_server(worker_count=1):

    with tempfile.TemporaryDirectory() as temp_dir:

        log_path = Path(temp_dir) / "server.log"

        with log_path.open("w") as log_file:
            process = subprocess.Popen(
                [
                    "stdbuf", "-oL", "-eL",
                    str(SERVER_PATH),
                    str(worker_count)
                ],
                stdout=log_file,
                stderr=subprocess.STDOUT
            )

        try:
            deadline = time.monotonic() + 10

            while True:
                if process.poll() is not None:
                    raise RuntimeError(
                        "Server terminated unexpectedly"
                    )

                if "Total workers:" in log_path.read_text():
                    break

                if time.monotonic() >= deadline:
                    raise TimeoutError(
                        "Server startup timeout"
                    )

                time.sleep(0.05)

            yield log_path

        except Exception:
            print("\n--- Server log ---", file=sys.stderr)
            print(log_path.read_text(), file=sys.stderr)
            raise

        finally:
            process.terminate()

            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
