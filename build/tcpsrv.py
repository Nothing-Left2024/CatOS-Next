#!/usr/bin/env python3
"""tcpsrv.py - threaded HTTP-ish test server for CatOS socktest.

Listens on 127.0.0.1:8000 (reachable from QEMU user-net as 10.0.2.2:8000)
and answers every connection with a fixed 200 response.  Threaded, so the
four concurrent connections of `socktest` are all served.
"""
import socket
import threading

RESP = (b"HTTP/1.1 200 OK\r\n"
        b"Content-Type: text/plain\r\n"
        b"Content-Length: 12\r\n"
        b"Connection: close\r\n\r\n"
        b"hello catos\n")


def handle(c):
    try:
        c.settimeout(3.0)
        try:
            c.recv(2048)
        except Exception:
            pass
        c.sendall(RESP)
    except Exception:
        pass
    finally:
        try:
            c.close()
        except Exception:
            pass


def main():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('127.0.0.1', 8000))
    s.listen(16)
    print('tcpsrv: listening on 127.0.0.1:8000')
    while True:
        c, _ = s.accept()
        threading.Thread(target=handle, args=(c,), daemon=True).start()


if __name__ == '__main__':
    main()
