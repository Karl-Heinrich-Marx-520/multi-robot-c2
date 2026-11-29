"""Exercise the public center and C++ simulated-car reliable UDP interfaces."""
import socket
import subprocess
import sys
import time


def unused_port(excluded=()):
    for _ in range(20):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
            if port not in excluded:
                return port
    raise AssertionError("Could not allocate distinct UDP ports")


def main():
    center_port = unused_port()
    car_port = unused_port({center_port})
    car = subprocess.Popen([sys.argv[2], "--car-port", str(car_port), "--center-port", str(center_port)],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        ready = car.stdout.readline()
        assert "Simulated car listening" in ready, (ready, car.stderr.read())
        center = subprocess.run([sys.argv[1], "--guide", "--center-port", str(center_port),
                                 "--car-port", str(car_port), "--uav-port", str(unused_port({center_port, car_port})),
                                 "--dog-port", str(unused_port({center_port, car_port}))],
                                capture_output=True, text=True, timeout=12)
        assert center.returncode == 0, (center.stdout, center.stderr)
        assert "ACK accepted=true" in center.stdout, center.stdout
        assert "RESULT status=SUCCESS" in center.stdout, center.stdout
        car.terminate()
        output, error = car.communicate(timeout=3)
        assert "execute once" in output, (output, error)
    finally:
        if car.poll() is None:
            car.kill()
            car.wait()
    print("Center Io and car ReliableUdp completed GUIDE with ACK and RESULT.")


if __name__ == "__main__":
    main()
