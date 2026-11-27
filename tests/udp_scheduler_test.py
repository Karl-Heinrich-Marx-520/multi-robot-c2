"""Exercise blockage dispatch and independent results over four UDP ports."""
import json
import socket
import subprocess
import sys
import time
import uuid


def message(kind, source, session, destination_session, trace, body):
    return {"version": 1, "type": kind, "msg_id": uuid.uuid4().hex,
            "session_id": session, "dst_session_id": destination_session,
            "src_id": source, "dst_id": "c2", "trace_id": trace,
            "ts_mono_ms": int(time.monotonic() * 1000), "body": body}


def receive(sock):
    data, address = sock.recvfrom(1201)
    return json.loads(data.decode("utf-8")), address


def main():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as dog, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as uav, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as car, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as center:
        for peer in (dog, uav, car, center):
            peer.bind(("127.0.0.1", 0))
            peer.settimeout(4)
        center_port = center.getsockname()[1]
        ports = [peer.getsockname()[1] for peer in (car, uav, dog)]
        center.close()
        process = subprocess.Popen([sys.argv[1], "--run", "--center-port", str(center_port),
                                    "--car-port", str(ports[0]), "--uav-port", str(ports[1]),
                                    "--dog-port", str(ports[2])],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            assert "Scheduler listening" in process.stdout.readline()
            trace = uuid.uuid4().hex
            dog_session = uuid.uuid4().hex
            event = message("EVENT", "dog_01", dog_session, None, trace,
                            {"event_code": "A_BLOCKED", "severity": 1,
                             "payload": {"channel": "A", "block_ratio": 0.8}})
            dog.sendto(json.dumps(event).encode(), ("127.0.0.1", center_port))
            receipt, _ = receive(dog)
            assert receipt["type"] == "RECEIPT"
            assert receipt["body"]["ack_for_msg_id"] == event["msg_id"]
            observe, _ = receive(uav)
            guide, _ = receive(car)
            assert observe["body"]["action"] == "OBSERVE"
            assert guide["body"]["action"] == "GUIDE"
            assert observe["trace_id"] == guide["trace_id"] == trace
            assert observe["body"]["task_id"] != guide["body"]["task_id"]

            event["msg_id"] = uuid.uuid4().hex
            dog.sendto(json.dumps(event).encode(), ("127.0.0.1", center_port))
            duplicate_receipt, _ = receive(dog)
            assert duplicate_receipt["body"]["ack_for_msg_id"] == event["msg_id"]

            for peer, task, device, accepted, status in (
                    (uav, observe, "uav_01", False, None),
                    (car, guide, "car_01", True, "SUCCESS")):
                session = uuid.uuid4().hex
                ack = message("ACK", device, session, task["session_id"], trace,
                              {"ack_for_msg_id": task["msg_id"],
                               "task_id": task["body"]["task_id"], "accepted": accepted,
                               "reject_reason": None if accepted else "BUSY"})
                peer.sendto(json.dumps(ack).encode(), ("127.0.0.1", center_port))
                if status:
                    result = message("RESULT", device, session, task["session_id"], trace,
                                     {"task_id": task["body"]["task_id"],
                                      "status": status, "detail": {"arrived": True}})
                    peer.sendto(json.dumps(result).encode(), ("127.0.0.1", center_port))
                    result_receipt, _ = receive(peer)
                    assert result_receipt["body"]["ack_for_msg_id"] == result["msg_id"]
            # Keep the process alive just long enough for buffered output to flush.
            time.sleep(0.1)
        finally:
            process.terminate()
            output, error = process.communicate(timeout=5)
            assert process.returncode is not None, error
            assert "REJECTED" in output and "SUCCESS" in output, (output, error)


if __name__ == "__main__":
    main()
