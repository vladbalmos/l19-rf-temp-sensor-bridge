import argparse
import queue
import socket
import struct
import threading

# Message framing: 2-byte big-endian body length, then the ASCII body.
LENGTH_PREFIX = struct.Struct("!H")


def exchange(host, port, payload, result):
    try:
        with socket.create_connection((host, port)) as connection:
            connection.sendall(payload)
            connection.settimeout(30)
            confirmation = connection.recv(4096)
            if not confirmation:
                raise ConnectionError("Server closed the connection before confirming")
    except Exception as error:
        result.put(error)
    else:
        result.put(confirmation)


def main():
    parser = argparse.ArgumentParser(description="Send key:value pairs over TCP.")
    parser.add_argument("host")
    parser.add_argument("port", type=int)
    parser.add_argument(
        "pairs", nargs="+", metavar="KEY:VALUE",
        help="one or more KEY:VALUE pairs or alternating KEY VALUE arguments",
    )
    args = parser.parse_args()

    pairs = args.pairs
    if ":" in pairs[0]:
        if any(":" not in pair for pair in pairs):
            parser.error("each pair must have the form KEY:VALUE")
    else:
        if len(pairs) % 2:
            parser.error("each key must have a value")
        keys = pairs[::2]
        if any(":" in key for key in keys):
            parser.error("keys cannot contain ':'")
        pairs = [f"{key}:{value}" for key, value in zip(keys, pairs[1::2])]

    # Each pair on its own line, prefixed with the body length.
    try:
        body = "\n".join(pairs).encode("ascii")
    except UnicodeEncodeError:
        parser.error("keys and values must be ASCII")
    if len(body) > 0xFFFF:
        parser.error(f"message is {len(body)} bytes; the limit is {0xFFFF}")
    payload = LENGTH_PREFIX.pack(len(body)) + body
    result = queue.SimpleQueue()
    # Keep the main thread responsive to Ctrl+C while Windows socket calls block.
    threading.Thread(
        target=exchange, args=(args.host, args.port, payload, result), daemon=True,
    ).start()
    while True:
        try:
            confirmation = result.get(timeout=0.5)
            break
        except queue.Empty:
            continue

    if isinstance(confirmation, Exception):
        raise confirmation
    print(confirmation.decode("utf-8"), end="")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        raise SystemExit(130) from None
