"""Launch the C++ reliable-UDP car peer built from io/tools/sim_car.cpp."""
import argparse
import pathlib
import subprocess


def run(car_port, center_port, binary=None):
    root = pathlib.Path(__file__).resolve().parents[1]
    candidates = [root / "build/dev/bin/c2_sim_car.exe", root / "build/dev/bin/c2_sim_car",
                  root / "build/ci/bin/Debug/c2_sim_car.exe", root / "build/ci/bin/c2_sim_car"]
    executable = pathlib.Path(binary) if binary else next((path for path in candidates if path.is_file()), None)
    if executable is None:
        raise SystemExit("Build the project first, or pass --binary PATH to c2_sim_car.")
    process = subprocess.Popen([str(executable), "--car-port", str(car_port), "--center-port", str(center_port)])
    try:
        return process.wait()
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--car-port", type=int, default=19001)
    parser.add_argument("--center-port", type=int, default=19000)
    parser.add_argument("--binary")
    args = parser.parse_args()
    try:
        raise SystemExit(run(args.car_port, args.center_port, args.binary))
    except KeyboardInterrupt:
        pass
