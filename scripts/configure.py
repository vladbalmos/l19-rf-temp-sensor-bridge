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

# Where the device listens while it runs its setup access point: its own AP
# address (WIFI_AP_ADDR in src/wifi.h) and the TCP server port (PORT in
# src/tcp_server.c).
DEFAULT_HOST = "192.168.4.1"
DEFAULT_PORT = 3000


def is_pair_token(token):
    """True if token is a known key or a KEY:VALUE pair, so not a host or port."""
    return token.split(":", 1)[0] in ALLOWED_KEYS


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
        usage="%(prog)s [-h] [host [port]] KEY:VALUE [KEY:VALUE ...]",
    )
    # host and port are optional and come first, so they are split off by hand:
    # argparse cannot tell an optional positional from the pairs that follow it.
    parser.add_argument(
        "args", nargs="+", metavar="[host [port]] KEY:VALUE",
        help=f"host defaults to {DEFAULT_HOST} and port to {DEFAULT_PORT}, "
             "where the device listens in setup access point mode; port can "
             "only be given after host. Then ssid:NAME, optionally "
             "psk:PASSWORD, and optionally mqtt_host:HOST with mqtt_port:PORT, "
             "as KEY:VALUE pairs or alternating KEY VALUE arguments; psk "
             f"defaults to an empty string, mqtt_port to {DEFAULT_MQTT_PORT}; "
             "leaving out mqtt_host keeps the broker stored on the device",
    )
    args = parser.parse_args()

    pairs = args.args
    device_host, device_port = DEFAULT_HOST, DEFAULT_PORT
    if not is_pair_token(pairs[0]):
        device_host, pairs = pairs[0], pairs[1:]
        if pairs and not is_pair_token(pairs[0]):
            if not (pairs[0].isascii() and pairs[0].isdigit()
                    and 0 < int(pairs[0]) <= 0xFFFF):
                parser.error(f"port must be a number from 1 to 65535, got {pairs[0]!r}")
            device_port, pairs = int(pairs[0]), pairs[1:]
    if not pairs:
        parser.error("no KEY:VALUE pairs given; ssid is required")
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
        target=exchange, args=(device_host, device_port, payload, result), daemon=True,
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
