"""Fault injection against the C++ library using an independently written raw UDP peer."""
import contextlib
import json
import socket
import subprocess
import sys
import time
import uuid


def new_id():
    return uuid.uuid4().hex


@contextlib.contextmanager
def endpoint(mode):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        sock.settimeout(2)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            center_port = reserve.getsockname()[1]
        process = subprocess.Popen([sys.argv[1], mode, str(center_port), str(sock.getsockname()[1])],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        line = process.stdout.readline().strip()
        assert line.startswith("SESSION "), line
        peer = Peer(sock, center_port, line.split()[1])
        try:
            yield process, peer
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


class Peer:
    def __init__(self, sock, port, center_session):
        self.sock = sock
        self.address = ("127.0.0.1", port)
        self.center_session = center_session
        self.session = new_id()

    def frame(self, body, kind="LINK", transport=None, msg_id=None):
        value = {"version": 2, "type": kind, "msg_id": msg_id or new_id(),
                 "session_id": self.session, "dst_session_id": self.center_session,
                 "src_id": "car_01", "dst_id": "c2", "trace_id": new_id() if kind != "LINK" else None,
                 "ts_mono_ms": int(time.monotonic() * 1000), "body": body}
        if transport:
            value["transport"] = transport
        return value

    def send(self, value):
        self.sock.sendto(json.dumps(value, separators=(",", ":")).encode(), self.address)

    def receive(self):
        raw, address = self.sock.recvfrom(1201)
        assert address == self.address
        value = json.loads(raw)
        assert value["version"] == 2
        return value

    def wait(self, predicate):
        end = time.monotonic() + 2
        while time.monotonic() < end:
            value = self.receive()
            if predicate(value):
                return value
        raise AssertionError("No matching frame")

    def handshake_as_receiver(self):
        opening = self.wait(lambda value: value["body"].get("kind") == "TRANSPORT_OPEN")
        stream, token = opening["body"]["stream_id"], new_id()
        self.send(self.frame({"kind": "TRANSPORT_READY", "stream_id": stream,
                              "nonce": opening["body"]["nonce"], "token": token}))
        return stream, token, opening["body"]["nonce"]

    def acknowledge(self, stream, token, seq):
        self.send(self.frame({"kind": "TRANSPORT_ACK", "stream_id": stream, "token": token, "ack_seq": seq}))

    def open_sender(self, stream=None):
        stream = stream or new_id()
        nonce = new_id()
        self.send(self.frame({"kind": "TRANSPORT_OPEN", "stream_id": stream, "nonce": nonce}))
        response = self.wait(lambda value: value["body"].get("kind") == "TRANSPORT_READY" and
                             value["body"]["stream_id"] == stream and value["body"]["nonce"] == nonce)
        assert response["dst_session_id"] == self.session
        return stream, response["body"]["token"], nonce

    def event(self, stream, token, seq, code, msg_id=None):
        return self.frame({"event_code": code, "severity": 0, "payload": {}}, "EVENT",
                          {"stream_id": stream, "token": token, "seq": seq}, msg_id)


def finish(process):
    out, error = process.communicate(timeout=5)
    assert process.returncode == 0, (out, error)
    return out


def retransmit():
    with endpoint("send") as (process, peer):
        # Drop the first OPEN; the second must preserve the stream ID.
        opening = peer.receive()
        stream, token, _ = peer.handshake_as_receiver()
        assert stream == opening["body"]["stream_id"]
        first = peer.wait(lambda value: "transport" in value and value["transport"]["seq"] == 1)
        second = peer.wait(lambda value: "transport" in value and value["transport"]["seq"] == 2)
        assert first["body"]["event_code"] == "FIRST" and second["body"]["event_code"] == "SECOND"
        # Wrong receiver session/token and an ACK beyond sent data must not clear the queue.
        original_session = peer.session
        peer.session = new_id()
        peer.acknowledge(stream, token, 2)
        peer.session = original_session
        peer.acknowledge(stream, new_id(), 2)
        peer.acknowledge(stream, token, 33)
        retry = peer.wait(lambda value: "transport" in value and value["transport"]["seq"] == 1)
        assert retry == first, "Retries must preserve all data fields"
        peer.acknowledge(stream, token, 2)
        out = finish(process)
        assert "FAILED" not in out and "PENDING 0" in out, out


def reorder_and_restart():
    with endpoint("receive") as (process, peer):
        stream, token, _ = peer.open_sender()
        first = peer.event(stream, token, 1, "ONE")
        second = peer.event(stream, token, 2, "TWO")
        peer.send(second)
        ack = peer.wait(lambda value: value["body"].get("kind") == "TRANSPORT_ACK")
        assert ack["body"]["ack_seq"] == 0
        # Outside the 32-packet receive window; must not be acknowledged or delivered.
        peer.send(peer.event(stream, token, 33, "OUTSIDE"))
        peer.send(first)
        ack = peer.wait(lambda value: value["body"].get("ack_seq") == 2)
        peer.send(first)  # Lost ACK causes retransmission, not repeated delivery.
        peer.send(peer.event(stream, token, 3, "DUPLICATE_ID", first["msg_id"]))
        peer.wait(lambda value: value["body"].get("ack_seq") == 3)
        old_session = peer.session
        peer.session = active_session = new_id()
        new_stream, new_token, _ = peer.open_sender()
        peer.send(peer.event(new_stream, new_token, 1, "NEW_SESSION"))
        peer.wait(lambda value: value["body"].get("stream_id") == new_stream and value["body"].get("ack_seq") == 1)
        # Replayed old DATA and OPEN cannot switch the receiver back.
        peer.send(first)
        peer.session = old_session
        peer.sock.settimeout(0.1)
        try:
            peer.open_sender(stream)
            raise AssertionError("Retired session was reactivated")
        except socket.timeout:
            pass
        finally:
            peer.sock.settimeout(2)
        peer.send(first)
        peer.session = active_session
        peer.send(peer.event(new_stream, new_token, 2, "AFTER_STALE"))
        peer.wait(lambda value: value["body"].get("stream_id") == new_stream and value["body"].get("ack_seq") == 2)
        out = finish(process)
        assert [line for line in out.splitlines() if line.startswith("RECEIVED")] == [
            "RECEIVED ONE", "RECEIVED TWO", "RECEIVED NEW_SESSION", "RECEIVED AFTER_STALE"], out


def expiry_and_capacity():
    with endpoint("expiry") as (process, peer):
        stream, token, _ = peer.handshake_as_receiver()
        first = peer.wait(lambda value: "transport" in value)
        assert first["type"] == "TASK"
        out = finish(process)
        assert "FAILED 1 1" in out and "FAILED 3 1" in out and "PENDING 0" in out, out
    with endpoint("capacity") as (process, peer):
        # Leave all packets unconfirmed: timeout drains the bounded queue.
        out = finish(process)
        assert "CAPACITY_OK" in out and out.count("FAILED ") == 128 and "PENDING 0" in out, out
        assert "FAILED 0 0" in out, out


def receiver_restart():
    with endpoint("restart") as (process, peer):
        old_stream, old_token, nonce = peer.handshake_as_receiver()
        peer.wait(lambda value: "transport" in value)
        # A new process responds with a new session/token. Old outstanding messages fail;
        # they must never be silently replayed into the new process.
        peer.session = new_id()
        peer.send(peer.frame({"kind": "TRANSPORT_READY", "stream_id": old_stream,
                              "nonce": nonce, "token": new_id()}))
        stream = None
        token = None
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline and stream is None:
            opening = peer.wait(lambda value: value["body"].get("kind") == "TRANSPORT_OPEN")
            candidate = opening["body"]["stream_id"]
            if candidate == old_stream:
                stale = peer.frame({"kind": "TRANSPORT_READY", "stream_id": candidate,
                                    "nonce": opening["body"]["nonce"], "token": new_id()})
                peer.send(stale)
                continue
            stream, token = candidate, new_id()
            peer.send(peer.frame({"kind": "TRANSPORT_READY", "stream_id": stream,
                                  "nonce": opening["body"]["nonce"], "token": token}))
        assert stream != old_stream
        # Delayed READY/ACK from the old stream cannot confirm the new one.
        peer.acknowledge(old_stream, old_token, 2)
        data = peer.wait(lambda value: "transport" in value and value["transport"]["stream_id"] == stream)
        assert data["transport"]["seq"] == 1 and data["body"]["event_code"] == "NEW_STREAM"
        peer.acknowledge(stream, token, 1)
        out = finish(process)
        assert out.count("FAILED 2 1") == 2 and "PENDING 0" in out, out


if __name__ == "__main__":
    retransmit()
    reorder_and_restart()
    expiry_and_capacity()
    receiver_restart()
    print("Loss, duplicate, reorder, window, deadline, backpressure and restart checks passed.")
