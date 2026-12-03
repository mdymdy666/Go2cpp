"""TLS 前置代理：/whip/ /whep/ → 8889（剥离前缀），/hls/ → 8888，其余 → 30080。"""
import select
import socket
import ssl
import sys
import threading

LISTEN = int(sys.argv[1])
CERT, KEY = sys.argv[2], sys.argv[3]
UPSTREAM = {"whip": ("127.0.0.1", 8889), "whep": ("127.0.0.1", 8889),
            "hls": ("127.0.0.1", 8888)}
DEFAULT = ("127.0.0.1", 30080)
STRIP = {"whip", "whep"}  # MediaMTX 的 WHIP/WHEP 端点不带前缀，必须剥离


def pick(path):
    """返回 (host, port, upstream_path)。"""
    seg = path.lstrip("/").split("/", 1)[0].split("?")[0]
    host, port = UPSTREAM.get(seg, DEFAULT)
    upstream_path = path
    if seg in STRIP:
        upstream_path = path[len("/" + seg):] or "/"
    return host, port, upstream_path


def pipe(src, dst):
    try:
        while True:
            data = src.recv(65536)
            if not data:
                break
            dst.sendall(data)
    except OSError:
        pass
    finally:
        try:
            dst.shutdown(socket.SHUT_WR)
        except OSError:
            pass


def handle(conn):
    try:
        head = b""
        while b"\r\n\r\n" not in head and len(head) < 65536:
            chunk = conn.recv(4096)
            if not chunk:
                return
            head += chunk
        first = head.split(b"\r\n", 1)[0].decode("latin-1", "replace")
        parts = first.split()
        path = parts[1] if len(parts) > 1 else "/"
        host, port, upstream_path = pick(path)
        # 重写请求行里的路径（保留方法与版本）
        if len(parts) >= 3:
            parts[1] = upstream_path
            first = " ".join(parts)
            rest = head.split(b"\r\n", 1)[1] if b"\r\n" in head else b""
            head = first.encode("latin-1") + b"\r\n" + rest
        upstream = socket.create_connection((host, port), timeout=30)
        upstream.sendall(head)
        threading.Thread(target=pipe, args=(upstream, conn), daemon=True).start()
        pipe(conn, upstream)
    except OSError:
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(CERT, KEY)
srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", LISTEN))
srv.listen(256)
print(f"tls_proxy listening {LISTEN} (strip whip/whep)", flush=True)
while True:
    raw, _ = srv.accept()
    try:
        tls = ctx.wrap_socket(raw, server_side=True)
    except ssl.SSLError:
        raw.close()
        continue
    threading.Thread(target=handle, args=(tls,), daemon=True).start()
