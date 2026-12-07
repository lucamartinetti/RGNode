#!/usr/bin/env python3
"""A radio channel for the interop runs: what one station sends, every other
station in reach hears.

    air.py --name NAME --ports P0,P1,... [--reach P0,P1,...]

Listens on one TCP port per station. Each station connects to its own port
and speaks Reticulum's TCP framing (HDLC), as host_node and a Python
TCPClientInterface do. A whole frame from a station in reach is passed to
every other station in reach, as it came. A station out of reach stays
connected, hears nothing and is not heard: a radio too far away, which does
not know it. --reach names the stations in reach at the start (default:
all).

Takes JSON commands on stdin, one per line, as the agents of these runs do:
    reach {port, on}    put a station in or out of reach
    quit
Events: ready; reach {port, on}.
"""
import argparse
import json
import socket
import sys
import threading

FLAG = 0x7E


class Station:
    def __init__(self, port, reach):
        self.port = port
        self.reach = reach
        self.connection = None
        self.sending = threading.Lock()


def emit(**event):
    sys.stdout.write(json.dumps(event) + "\n")
    sys.stdout.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--ports", required=True, help="one port per station, with commas between")
    parser.add_argument("--reach", help="the ports of the stations in reach at the start (default: all)")
    parser.add_argument("--config", help="not used; the runs give every agent one")
    parser.add_argument("--workdir", help="not used")
    args = parser.parse_args()

    ports = [int(port) for port in args.ports.split(",")]
    reach = [int(port) for port in args.reach.split(",")] if args.reach else ports
    stations = {port: Station(port, port in reach) for port in ports}
    lock = threading.Lock()

    def heard(sender, frame):
        with lock:
            if not sender.reach:
                return
            listeners = [(station, station.connection) for station in stations.values()
                         if station is not sender and station.reach and station.connection is not None]
        for station, connection in listeners:
            try:
                with station.sending:
                    connection.sendall(bytes([FLAG]) + frame + bytes([FLAG]))
            except OSError:
                pass

    def serve(station):
        listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("127.0.0.1", station.port))
        listener.listen(1)
        while True:
            connection, _ = listener.accept()
            connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            with lock:
                station.connection = connection
            received = b""
            while True:
                try:
                    data = connection.recv(4096)
                except OSError:
                    data = b""
                if not data:
                    break
                received += data
                # Frames lie between two flags; the flag that ends one may
                # start the next.
                while True:
                    start = received.find(FLAG)
                    if start < 0:
                        received = b""
                        break
                    end = received.find(FLAG, start + 1)
                    if end < 0:
                        received = received[start:]
                        break
                    frame = received[start + 1:end]
                    received = received[end:]
                    if frame:
                        heard(station, frame)
            with lock:
                if station.connection is connection:
                    station.connection = None
            connection.close()

    for station in stations.values():
        threading.Thread(target=serve, args=(station,), daemon=True).start()
    emit(event="ready", name=args.name)

    for line in sys.stdin:
        try:
            command = json.loads(line)
        except ValueError:
            continue
        if command.get("cmd") == "reach":
            with lock:
                stations[command["port"]].reach = bool(command["on"])
            emit(event="reach", port=command["port"], on=bool(command["on"]))
        elif command.get("cmd") == "quit":
            break
    emit(event="bye")


if __name__ == "__main__":
    main()
