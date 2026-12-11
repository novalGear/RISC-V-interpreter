import os
import subprocess
import sys
import unittest


class StdioHostIoIntegrationTest(unittest.TestCase):
    def setUp(self):
        self.interpreter = sys.argv[1]
        self.echo_elf = sys.argv[2]

    def test_pipe_read_returns_available_short_read(self):
        read_fd, write_fd = os.pipe()
        process = subprocess.Popen(
            [self.interpreter, self.echo_elf],
            stdin=read_fd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        os.close(read_fd)
        try:
            os.write(write_fd, b"x")
            try:
                status = process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                self.fail("interpreter waited for EOF instead of returning a short read")
        finally:
            os.close(write_fd)

        output, error = process.communicate()
        self.assertEqual(status, 1, error.decode(errors="replace"))
        self.assertEqual(output, b"x")

    def test_broken_output_pipe_is_reported_without_sigpipe_termination(self):
        read_fd, write_fd = os.pipe()
        os.close(read_fd)
        process = subprocess.Popen(
            [self.interpreter, self.echo_elf],
            stdin=subprocess.PIPE,
            stdout=write_fd,
            stderr=subprocess.PIPE,
        )
        os.close(write_fd)
        try:
            _, error = process.communicate(input=b"x", timeout=2)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()
            self.fail("interpreter did not terminate after writing to a closed pipe")

        self.assertEqual(process.returncode, 125, error.decode(errors="replace"))
        self.assertIn(b"stdout write failed", error)
        self.assertIn(b"Broken pipe", error)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} <interpreter> <echo-elf>")
    unittest.main(argv=[sys.argv[0]], verbosity=2)
