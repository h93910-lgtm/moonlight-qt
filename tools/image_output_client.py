#!/usr/bin/env python3
"""
Example client for the Moonlight Qt "Image Output" service.

Protocol (v1), all integers little-endian:

  Offset  Size  Field
  0       4     magic bytes: 'M' 'L' 'I' 'F'
  4       1     protocol version (currently 1)
  5       1     image format (1 = JPEG)
  6       4     frame width  (pixels)
  10      4     frame height (pixels)
  14      4     image data length (bytes)
  18      N     image data (JPEG)

The server sends one frame per 100 ms (10 FPS) and only ever sends the most
recent decoded frame, so the stream never backs up.

Usage:
    pip install opencv-python numpy
    python tools/image_output_client.py [host] [port]

Defaults: host=127.0.0.1 port=11111
Press 'q' or close the window to quit.
"""

import socket
import struct
import sys

import cv2
import numpy as np

HEADER_SIZE = 18
MAGIC = b"MLIF"
FORMAT_JPEG = 1


def recv_exact(sock: socket.socket, n: int):
    """Read exactly n bytes from the socket, or raise."""
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("connection closed by server")
        buf.extend(chunk)
    return bytes(buf)


def recv_frame(sock: socket.socket):
    """Receive one image frame. Returns a BGR numpy array (OpenCV format)."""
    header = recv_exact(sock, HEADER_SIZE)
    magic, version, fmt, width, height, data_len = struct.unpack("<4sBBIII", header)
    if magic != MAGIC:
        raise ValueError(f"bad magic bytes: {magic!r}")
    if version != 1:
        raise ValueError(f"unsupported protocol version: {version}")
    if fmt != FORMAT_JPEG:
        raise ValueError(f"unsupported image format: {fmt}")
    data = recv_exact(sock, data_len)
    img = cv2.imdecode(np.frombuffer(data, dtype=np.uint8), cv2.IMREAD_COLOR)
    if img is None:
        raise ValueError("cv2 failed to decode JPEG data")
    return img


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 11111

    print(f"Connecting to Moonlight image output at {host}:{port} ...")
    sock = socket.create_connection((host, port), timeout=10)
    sock.settimeout(30)
    print("Connected. Waiting for frames (press 'q' to quit).")

    try:
        while True:
            try:
                img = recv_frame(sock)
            except (ConnectionError, ValueError) as e:
                print(f"Stream ended: {e}")
                break
            cv2.imshow("Moonlight Image Output", img)
            if cv2.waitKey(1) & 0xFF == ord("q"):
                break
    except KeyboardInterrupt:
        pass
    finally:
        sock.close()
        cv2.destroyAllWindows()


if __name__ == "__main__":
    main()