"""Exercise A_BLOCKED dispatch through the public reliable UDP v2 interface."""
import json
import select
import socket
import subprocess
import sys
import time
import uuid


def ident():
    return uuid.uuid4().hex


class Peer:
    def __init__(self, sock, source, center_port):
        self.sock = sock
        self.source = source
        self.address = ("127.0.0.1", center_port)
        self.session = ident()
        self.center_session = None
        self.tx_stream = ident()
        self.tx_nonce = ident()
        self.tx_token = None
        self.tx_seq = 0
        self.rx_streams = {}
        self.received = []

    def frame(self, kind, body, trace=None, transport=None, msg_id=None):
        result = {"version": 2, "type": kind, "msg_id": msg_id or ident(),
                  "session_id": self.session, "dst_session_id": self.center_session,
                  "src_id": self.source, "dst_id": "c2", "trace_id": trace,
                  "ts_mono_ms": int(time.monotonic() * 1000), "body": body}
        if transport:
            result["transport"] = transport
        return result

    def send(self, frame):
        self.sock.sendto(json.dumps(frame, separators=(",", ":")).encode(), self.address)

    def open_sender(self):
        self.send(self.frame("LINK", {"kind": "TRANSPORT_OPEN", "stream_id": self.tx_stream,
                                      "nonce": self.tx_nonce}))

    def send_business(self, kind, body, trace, msg_id=None):
        assert self.tx_token and self.center_session
        self.tx_seq += 1
        frame = self.frame(kind, body, trace,
                           {"stream_id": self.tx_stream, "token": self.tx_token,
                            "seq": self.tx_seq}, msg_id)
        self.send(frame)
        return frame

    def receive(self):
        data, address = self.sock.recvfrom(1201)
        assert address == self.address and len(data) <= 1200
        incoming = json.loads(data.decode("utf-8"))
        assert incoming["version"] == 2
        body = incoming["body"]
        if incoming["type"] == "LINK" and body.get("kind") == "TRANSPORT_OPEN":
            self.center_session = incoming["session_id"]
            stream = body["stream_id"]
            token, next_seq = self.rx_streams.setdefault(stream, (ident(), 1))
            self.send(self.frame("LINK", {"kind": "TRANSPORT_READY", "stream_id": stream,
                                          "nonce": body["nonce"], "token": token}))
        elif incoming["type"] == "LINK" and body.get("kind") == "TRANSPORT_READY":
            if body["stream_id"] == self.tx_stream and body["nonce"] == self.tx_nonce:
                self.center_session = incoming["session_id"]
                self.tx_token = body["token"]
        elif "transport" in incoming:
            transport = incoming["transport"]
            stream = transport["stream_id"]
            token, next_seq = self.rx_streams[stream]
            assert transport["token"] == token
            if transport["seq"] == next_seq:
                self.received.append(incoming)
                next_seq += 1
                self.rx_streams[stream] = (token, next_seq)
            self.send(self.frame("LINK", {"kind": "TRANSPORT_ACK", "stream_id": stream,
                                          "token": token, "ack_seq": next_seq - 1}))

    def messages(self, kind):
        return [value for value in self.received if value["type"] == kind]


def pump_until(peers, predicate, timeout=8):
    deadline = time.monotonic() + timeout
    while not predicate():
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise AssertionError("Timed out waiting for reliable UDP business messages")
        readable, _, _ = select.select([peer.sock for peer in peers], [], [], remaining)
        for peer in peers:
            if peer.sock in readable:
                peer.receive()


def main():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as dog_sock, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as uav_sock, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as car_sock, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
        for sock in (dog_sock, uav_sock, car_sock, reserve):
            sock.bind(("127.0.0.1", 0))
        center_port = reserve.getsockname()[1]
        car_port, uav_port, dog_port = (sock.getsockname()[1]
                                        for sock in (car_sock, uav_sock, dog_sock))
        reserve.close()
        process = subprocess.Popen([sys.argv[1], "--run", "--center-port", str(center_port),
                                    "--car-port", str(car_port), "--uav-port", str(uav_port),
                                    "--dog-port", str(dog_port)],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        dog = Peer(dog_sock, "dog_01", center_port)
        uav = Peer(uav_sock, "uav_01", center_port)
        car = Peer(car_sock, "car_01", center_port)
        peers = (dog, uav, car)
        try:
            assert "Scheduler listening" in process.stdout.readline()
            dog.open_sender()
            pump_until(peers, lambda: dog.tx_token is not None)
            trace = ident()
            event = dog.send_business("EVENT", {"event_code": "A_BLOCKED", "severity": 1,
                                                "payload": {"channel": "A", "block_ratio": 0.8}},
                                      trace)
            pump_until(peers, lambda: len(dog.messages("RECEIPT")) == 1 and
                       len(uav.messages("TASK")) == 1 and len(car.messages("TASK")) == 1)
            observe, guide = uav.messages("TASK")[0], car.messages("TASK")[0]
            assert observe["body"]["action"] == "OBSERVE"
            assert guide["body"]["action"] == "GUIDE"
            assert observe["trace_id"] == guide["trace_id"] == trace
            assert observe["body"]["task_id"] != guide["body"]["task_id"]
            assert dog.messages("RECEIPT")[0]["body"]["ack_for_msg_id"] == event["msg_id"]

            duplicate = dog.send_business("EVENT", event["body"], trace)
            pump_until(peers, lambda: len(dog.messages("RECEIPT")) == 2)
            assert dog.messages("RECEIPT")[1]["body"]["ack_for_msg_id"] == duplicate["msg_id"]
            assert len(uav.messages("TASK")) == len(car.messages("TASK")) == 1

            uav.open_sender()
            car.open_sender()
            pump_until(peers, lambda: uav.tx_token is not None and car.tx_token is not None)
            uav.send_business("ACK", {"ack_for_msg_id": observe["msg_id"],
                                      "task_id": observe["body"]["task_id"],
                                      "accepted": False, "reject_reason": "BUSY"}, trace)
            car.send_business("ACK", {"ack_for_msg_id": guide["msg_id"],
                                      "task_id": guide["body"]["task_id"],
                                      "accepted": True, "reject_reason": None}, trace)
            result = car.send_business("RESULT", {"task_id": guide["body"]["task_id"],
                                                   "status": "SUCCESS", "detail": {"arrived": True}},
                                       trace)
            pump_until(peers, lambda: any(value["body"]["ack_for_msg_id"] == result["msg_id"]
                                          for value in car.messages("RECEIPT")))
            assert len(uav.messages("TASK")) == len(car.messages("TASK")) == 1
        finally:
            if process.poll() is None:
                process.terminate()
            output, error = process.communicate(timeout=5)
        assert "REJECTED" in output and "SUCCESS" in output, (output, error)
    print("Reliable UDP v2 A_BLOCKED dispatch completed with independent task results.")


if __name__ == "__main__":
    main()
