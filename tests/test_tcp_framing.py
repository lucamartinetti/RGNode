import socket
import time


def _wait_for_log(rgnode, pattern: str, since: float, timeout: float = 5.0) -> str | None:
    deadline = time.monotonic() + timeout
    pattern = pattern.lower()
    while time.monotonic() < deadline:
        for line, timestamp in rgnode.log_lines:
            if timestamp >= since and pattern in line.lower():
                return line
        time.sleep(0.02)
    return None


def test_tcp_server_detects_hdlc_and_kiss_per_client(rgnode, rgnode_tcp_endpoint):
    host, port = rgnode_tcp_endpoint
    assert _wait_for_log(rgnode, f"Server listening on port {port}", 0, timeout=15.0), (
        "RGNode TCP server did not become ready"
    )

    for delimiter, expected in ((b"\x7e", "framing: HDLC"), (b"\xc0", "framing: KISS")):
        with socket.create_connection((host, port), timeout=5.0) as client:
            started = time.time()
            client.sendall(delimiter)
            assert _wait_for_log(rgnode, expected, started), (
                f"RGNode did not detect {expected} from first delimiter"
            )