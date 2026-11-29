import argparse
import socket


SOCKET_POLL_INTERVAL = 0.5


def echo(client):
    client.settimeout(SOCKET_POLL_INTERVAL)
    pending = memoryview(b"")
    while True:
        try:
            if pending:
                pending = pending[client.send(pending):]
            else:
                data = client.recv(4096)
                if not data:
                    return
                pending = memoryview(data)
        except TimeoutError:
            continue


def main():
    parser = argparse.ArgumentParser(description="Echo incoming data over TCP.")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9000)
    args = parser.parse_args()

    with socket.socket() as server:
        server.bind((args.host, args.port))
        server.listen()
        # Windows can defer Ctrl+C while a socket call waits indefinitely.
        server.settimeout(SOCKET_POLL_INTERVAL)
        host, port = server.getsockname()
        print(f"Listening on {host}:{port}", flush=True)

        while True:
            try:
                client, _ = server.accept()
            except TimeoutError:
                continue
            with client:
                echo(client)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
