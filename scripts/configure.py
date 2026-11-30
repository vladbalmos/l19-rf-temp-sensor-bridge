import argparse
import queue
import socket
import struct
import threading

# Message framing: 2-byte big-endian body length, then the ASCII body.
LENGTH_PREFIX = struct.Struct("!H")

# Keys the device accepts, in the order they are sent. psk is optional and
# defaults to an empty string (open network). The MQTT keys are optional: when
# left out, the device keeps its stored broker. mqtt_port needs mqtt_host and
# defaults to DEFAULT_MQTT_PORT.
ALLOWED_KEYS = ("ssid", "psk", "mqtt_host", "mqtt_port")
DEFAULT_MQTT_PORT = 1883

# The device stores values of at most this many bytes.
MAX_VALUE_LEN = 128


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
        description="Send Wi-Fi (ssid, optional psk) and optional MQTT broker "
                    "(mqtt_host, mqtt_port) configuration over TCP.",
    )
    parser.add_argument("host")
    parser.add_argument("port", type=int)
    parser.add_argument(
        "pairs", nargs="+", metavar="KEY:VALUE",
        help="ssid:NAME, optionally psk:PASSWORD, and optionally "
             "mqtt_host:HOST with mqtt_port:PORT, as KEY:VALUE pairs or "
             "alternating KEY VALUE arguments; psk defaults to an empty string, "
             f"mqtt_port to {DEFAULT_MQTT_PORT}; leaving out mqtt_host keeps "
             "the broker stored on the device",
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

    if "mqtt_host" in config:
        if not config["mqtt_host"]:
            parser.error("mqtt_host cannot be empty")
        port = config.get("mqtt_port", str(DEFAULT_MQTT_PORT))
        # The device accepts plain decimal only, so reject "+80", " 80", "0x50", "080".
        if not (port.isascii() and port.isdigit() and not port.startswith("0")
                and int(port) <= 0xFFFF):
            parser.error(f"mqtt_port must be a number from 1 to 65535, got {port!r}")
        config["mqtt_port"] = port
    elif "mqtt_port" in config:
        parser.error("mqtt_port requires mqtt_host")

    for key, value in config.items():
        if len(value.encode("utf-8")) > MAX_VALUE_LEN:
            parser.error(f"value for {key!r} is longer than {MAX_VALUE_LEN} bytes")

    # Each pair on its own line, prefixed with the body length.
    try:
        body = "\n".join(
            f"{key}:{config[key]}" for key in ALLOWED_KEYS if key in config
        ).encode("ascii")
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
