import argparse
import queue
import socket
import struct
import threading

# Message framing: 2-byte big-endian body length, then the ASCII body.
LENGTH_PREFIX = struct.Struct("!H")

# Keys the device accepts, in the order they are sent. psk is optional and
# defaults to an empty string (open network).
ALLOWED_KEYS = ("ssid", "psk")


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
    parser = argparse.ArgumentParser(
        description="Send Wi-Fi configuration (ssid, optional psk) over TCP.",
    )
    parser.add_argument("host")
    parser.add_argument("port", type=int)
    parser.add_argument(
        "pairs", nargs="+", metavar="KEY:VALUE",
        help="ssid:NAME and optionally psk:PASSWORD, as KEY:VALUE pairs or "
             "alternating KEY VALUE arguments; psk defaults to an empty string",
    )
    args = parser.parse_args()

    pairs = args.pairs
    if ":" in pairs[0]:
        if any(":" not in pair for pair in pairs):
            parser.error("each pair must have the form KEY:VALUE")
        items = [pair.split(":", 1) for pair in pairs]
    else:
        if len(pairs) % 2:
            parser.error("each key must have a value")
        keys = pairs[::2]
        if any(":" in key for key in keys):
            parser.error("keys cannot contain ':'")
        items = list(zip(keys, pairs[1::2]))

    config = {}
    for key, value in items:
        if key not in ALLOWED_KEYS:
            parser.error(
                f"unknown key {key!r}; allowed keys are: {', '.join(ALLOWED_KEYS)}"
            )
        if key in config:
            parser.error(f"key {key!r} given more than once")
        if "\n" in value or "\r" in value:
            parser.error(f"value for {key!r} cannot contain line breaks")
        config[key] = value

    if not config.get("ssid"):
        parser.error("ssid is required and cannot be empty")
    config.setdefault("psk", "")

    # Each pair on its own line, prefixed with the body length.
    try:
        body = "\n".join(f"{key}:{config[key]}" for key in ALLOWED_KEYS).encode("ascii")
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
