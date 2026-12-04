"""TLS 前置代理：/whip/、/whep/ → 8889，/hls/ → 8888，其余 → 30080。

每一条都是踩过的坑，不要"简化"掉：
1. 剥离 /whip /whep /hls 前缀（MediaMTX 端点是 /<path>/...）。
2. 转发 POST body（WHIP/WHEP 的 SDP 在 body 里）。
3. OPTIONS 预检直接 204 + CORS（MediaMTX 不处理）。
4. Connection: close（本代理每连接只 pick 一次上游，keep-alive 复用会串上游）。
5. ALPN=http/1.1（否则 Chrome 按 h2 发帧，代理解析不了）。
"""
import socket
import ssl
import sys
import threading

LISTEN = int(sys.argv[1])
CERT, KEY = sys.argv[2], sys.argv[3]
UPSTREAM = {"whip": ("127.0.0.1", 8889), "whep": ("127.0.0.1", 8889),
            "hls": ("127.0.0.1", 8888)}
DEFAULT = ("127.0.0.1", 30080)
STRIP = {"whip", "whep", "hls"}
# 公网穿透：/demo/01/.. → 30301，/demo/02/.. → 30302 …（剥掉 /demo/NN 前缀）
DEMO_PORTS = {"01": 30301, "02": 30302, "03": 30303,
              "04": 30304, "05": 30305, "06": 30306}


def pick(path):
    parts = path.lstrip("/").split("/", 2)
    seg = parts[0].split("?")[0]
    if seg == "demo" and len(parts) >= 2:
        num = parts[1].split("?")[0]
        if num in DEMO_PORTS:
            rest = "/" + (parts[2] if len(parts) > 2 else "")
            return "127.0.0.1", DEMO_PORTS[num], rest
    host, port = UPSTREAM.get(seg, DEFAULT)
    upstream_path = (path[len("/" + seg):] or "/") if seg in STRIP else path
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


def read_head(conn):
    buf = b""
    while b"\r\n\r\n" not in buf and len(buf) < 65536:
        chunk = conn.recv(4096)
        if not chunk:
            return None, None
        buf += chunk
    head, _, body = buf.partition(b"\r\n\r\n")
    return head, body


def content_length(head):
    for line in head.split(b"\r\n")[1:]:
        if line.lower().startswith(b"content-length:"):
            try:
                return int(line.split(b":", 1)[1].strip())
            except ValueError:
                return 0
    return 0


def handle(conn):
    try:
        head, body = read_head(conn)
        if head is None:
            return
        parts = head.split(b"\r\n", 1)[0].decode("latin-1", "replace").split()
        method = parts[0].upper() if parts else ""
        path = parts[1] if len(parts) > 1 else "/"

        if method == "OPTIONS":
            conn.sendall(
                b"HTTP/1.1 204 No Content\r\n"
                b"Access-Control-Allow-Origin: *\r\n"
                b"Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                b"Access-Control-Allow-Headers: Content-Type, Authorization\r\n"
                b"Access-Control-Max-Age: 600\r\n"
                b"Content-Length: 0\r\n"
                b"Connection: close\r\n\r\n")
            return

        host, port, upstream_path = pick(path)
        need = content_length(head)
        while len(body) < need:
            chunk = conn.recv(min(65536, need - len(body)))
            if not chunk:
                break
            body += chunk

        lines = head.split(b"\r\n")
        first = " ".join([parts[0], upstream_path] + parts[2:]).encode("latin-1")
        rebuilt = [first]
        for line in lines[1:]:
            if line.lower().startswith(b"connection:"):
                continue
            rebuilt.append(line)
        rebuilt.append(b"Connection: close")
        head = b"\r\n".join(rebuilt)

        upstream = socket.create_connection((host, port), timeout=30)
        upstream.sendall(head + b"\r\n\r\n" + body)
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
ctx.set_alpn_protocols(["http/1.1"])
srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", LISTEN))
srv.listen(256)
print(f"tls_proxy listening {LISTEN}", flush=True)
while True:
    raw, _ = srv.accept()
    try:
        tls = ctx.wrap_socket(raw, server_side=True)
    except ssl.SSLError:
        raw.close()
        continue
    threading.Thread(target=handle, args=(tls,), daemon=True).start()
