"""Exercise the v2 center guide flow against an independent UDP endpoint."""
import json
import socket
import subprocess
import sys
import time
import uuid


def ident():
    return uuid.uuid4().hex


def frame(kind, session, destination_session, trace, body, transport=None):
    result = {"version": 2, "type": kind, "msg_id": ident(), "session_id": session,
              "dst_session_id": destination_session, "src_id": "car_01", "dst_id": "c2",
              "trace_id": trace, "ts_mono_ms": int(time.monotonic() * 1000), "body": body}
    if transport:
        result["transport"] = transport
    return result


def main():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as car:
        car.bind(("127.0.0.1", 0))
        car.settimeout(8)
        car_port = car.getsockname()[1]
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            center_port = reserve.getsockname()[1]
        other_ports = [p for p in range(23000, 24000) if p not in {car_port, center_port}][:2]
        process = subprocess.Popen([sys.argv[1], "--guide", "--center-port", str(center_port),
                                    "--car-port", str(car_port), "--uav-port", str(other_ports[0]),
                                    "--dog-port", str(other_ports[1])], stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, text=True)
        try:
            center_session = None
            device_session = ident()
            stream_id = token = None
            while True:
                raw, source = car.recvfrom(1201)
                incoming = json.loads(raw.decode())
                assert source == ("127.0.0.1", center_port)
                center_session = incoming["session_id"]
                if incoming["body"].get("kind") != "TRANSPORT_OPEN":
                    if incoming["type"] == "TASK":
                        task = incoming
                        break
                    continue
                stream_id = incoming["body"]["stream_id"]
                token = ident()
                ready = frame("LINK", device_session, center_session, None,
                    {"kind": "TRANSPORT_READY", "stream_id": stream_id,
                     "nonce": incoming["body"]["nonce"], "token": token})
                car.sendto(json.dumps(ready).encode(), source)

            assert task["version"] == 2 and task["body"]["action"] == "GUIDE"
            assert task["src_id"] == "c2" and task["dst_id"] == "car_01"
            assert task["body"]["params"] == {"channel": "A", "target": "A_exit", "speed_mps": 0.5}
            assert task["transport"]["stream_id"] == stream_id and task["transport"]["token"] == token
            task_id, trace = task["body"]["task_id"], task["trace_id"]
            reverse_stream, reverse_nonce = ident(), ident()
            reverse_open = frame("LINK", device_session, center_session, None,
                {"kind": "TRANSPORT_OPEN", "stream_id": reverse_stream, "nonce": reverse_nonce})
            car.sendto(json.dumps(reverse_open).encode(), source)
            reverse_token = None
            while reverse_token is None:
                raw, _ = car.recvfrom(1201)
                control = json.loads(raw.decode())
                if control.get("body", {}).get("kind") == "TRANSPORT_READY" and \
                        control["body"].get("stream_id") == reverse_stream and \
                        control["body"].get("nonce") == reverse_nonce:
                    reverse_token = control["body"]["token"]
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as stranger:
                bad = frame("RESULT", device_session, center_session, trace,
                            {"task_id": task_id, "status": "FAILED", "detail": {}},
                            {"stream_id": reverse_stream, "token": reverse_token, "seq": 1})
                stranger.sendto(json.dumps(bad).encode(), source)

            ack = frame("ACK", device_session, center_session, trace,
                {"ack_for_msg_id": task["msg_id"], "task_id": task_id,
                 "accepted": True, "reject_reason": None},
                {"stream_id": reverse_stream, "token": reverse_token, "seq": 1})
            result = frame("RESULT", device_session, center_session, trace,
                {"task_id": task_id, "status": "SUCCESS", "detail": {"arrived": True}},
                {"stream_id": reverse_stream, "token": reverse_token, "seq": 2})
            for seq, reply in enumerate((ack, result), 1):
                car.sendto(json.dumps(reply).encode(), source)
                control = frame("LINK", device_session, center_session, None,
                    {"kind": "TRANSPORT_ACK", "stream_id": reverse_stream, "token": reverse_token, "ack_seq": seq})
                car.sendto(json.dumps(control).encode(), source)

            receipt = None
            while receipt is None:
                raw, _ = car.recvfrom(1201)
                incoming = json.loads(raw.decode())
                if incoming["type"] == "RECEIPT":
                    receipt = incoming
                elif incoming.get("body", {}).get("kind") == "TRANSPORT_OPEN":
                    ready = frame("LINK", device_session, center_session, None,
                        {"kind": "TRANSPORT_READY", "stream_id": stream_id,
                         "nonce": incoming["body"]["nonce"], "token": token})
                    car.sendto(json.dumps(ready).encode(), source)
                elif incoming.get("body", {}).get("kind") == "TRANSPORT_READY" and \
                        incoming["body"].get("stream_id") == reverse_stream:
                    pass
                elif incoming.get("body", {}).get("kind") == "TRANSPORT_ACK":
                    pass
                elif "transport" in incoming:
                    transport = incoming["transport"]
                    car.sendto(json.dumps(frame("LINK", device_session, center_session, None,
                        {"kind": "TRANSPORT_ACK", "stream_id": transport["stream_id"],
                         "token": transport["token"], "ack_seq": transport["seq"]})).encode(), source)
            assert receipt["body"]["ack_for_msg_id"] == result["msg_id"]
            receipt_transport = receipt["transport"]
            control = frame("LINK", device_session, center_session, None,
                {"kind": "TRANSPORT_ACK", "stream_id": receipt_transport["stream_id"],
                 "token": token, "ack_seq": receipt_transport["seq"]})
            car.sendto(json.dumps(control).encode(), source)
            output, error = process.communicate(timeout=5)
            assert process.returncode == 0, (output, error)
            assert "ACK accepted=true" in output and "RESULT status=SUCCESS" in output, output
            print(output, end="")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


if __name__ == "__main__":
    main()
