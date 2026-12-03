"""TLS 前置代理 v2（H37）：/whip/ /whep/ → 8889，/hls/ → 8888，其余 → 30080。

相对 v1 的两处优化：
1. **TLS 握手移出 accept 串行路径**：v1 在 accept 循环里 ctx.wrap_socket()，
   100 个新连接会逐个握手排队（实测 100 并发新连接 P99 48.6ms / 仅 629 rps）。
   v2 只 accept + 起线程，握手在工作线程内完成，可并行。
2. **上游连接复用**：对 30080 的 GET/HEAD 短响应做 HTTP/1.1 keep-alive 转发，
   per-upstream 小池（最多 8 条空闲）。8888 的 HLS（含 blocking playlist 长请求）
   与 8889 的 WHIP/WHEP 全部走隧道，绝不复用被占住的连接。
"""
import queue
import select
import socket
import ssl
import sys
import threading

LISTEN = int(sys.argv[1])
CERT, KEY = sys.argv[2], sys.argv[3]
UP = {"whip": ("127.0.0.1", 8889), "whep": ("127.0.0.1", 8889),
      "hls": ("127.0.0.1", 8888)}
DEFAULT = ("127.0.0.1", 30080)
POOL_MAX_IDLE = 8
POOL_MAX_BODY = 512 * 1024  # 超过 512KB 的响应不池化，回流式转发


def pick(path):
    seg = path.lstrip("/").split("/", 1)[0].split("?")[0]
    return UP.get(seg, DEFAULT)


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


_pools = {}
_pool_lock = threading.Lock()


def _pool_key(host, port):
    return (host, port)


def _alive(sock):
    """池中连接是否仍可用：可读即 EOF 或脏数据，均不可复用。"""
    try:
        readable, _, _ = select.select([sock], [], [], 0)
    except OSError:
        return False
    if not readable:
        return True
    try:
        sock.setblocking(False)
        try:
            data = sock.recv(1, socket.MSG_PEEK)
        finally:
            sock.setblocking(True)
    except (BlockingIOError, InterruptedError):
        return True
    except OSError:
        return False
    return data != b""


def new_upstream(host, port, timeout):
    sock = socket.create_connection((host, port), timeout=timeout)
    try:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    except OSError:
        pass
    return sock


def pool_get(host, port):
    key = _pool_key(host, port)
    while True:
        with _pool_lock:
            q = _pools.get(key)
        if q is None:
            return None
        try:
            sock = q.get_nowait()
        except queue.Empty:
            return None
        if _alive(sock):
            return sock
        try:
            sock.close()
        except OSError:
            pass


def pool_put(host, port, sock):
    key = _pool_key(host, port)
    if not _alive(sock):
        try:
            sock.close()
        except OSError:
            pass
        return
    with _pool_lock:
        q = _pools.setdefault(key, queue.LifoQueue(maxsize=POOL_MAX_IDLE))
    try:
        q.put_nowait(sock)
    except queue.Full:
        try:
            sock.close()
        except OSError:
            pass


def read_head(conn):
    """读到 \\r\\n\\r\\n；返回 (head, rest) 或 (None, b"")。"""
    head = b""
    while b"\r\n\r\n" not in head and len(head) < 65536:
        chunk = conn.recv(4096)
        if not chunk:
            return None, b""
        head += chunk
    head, _, rest = head.partition(b"\r\n\r\n")
    return head + b"\r\n\r\n", rest


def parse_request(head):
    lines = head.split(b"\r\n")
    parts = lines[0].split()
    method = parts[0] if parts else b""
    path = parts[1].decode("latin-1", "replace") if len(parts) > 1 else "/"
    close = False
    conn_hdr = b""
    for line in lines[1:]:
        name, _, value = line.partition(b":")
        low = name.strip().lower()
        if low == b"connection":
            conn_hdr = value.strip().lower()
            close = b"close" in conn_hdr
    return method, path, close, conn_hdr


def rewrite_head(head, conn_value):
    lines = head.split(b"\r\n")
    out = [lines[0]]
    for line in lines[1:]:
        if not line:
            continue
        name = line.partition(b":")[0].strip().lower()
        if name == b"connection":
            continue
        out.append(line)
    out.append(b"Connection: " + conn_value)
    return b"\r\n".join(out) + b"\r\n\r\n"


def read_response(sock):
    """读完整短响应；返回 (raw, reusable)。无法界定/过大返回 (None, False)。"""
    buf = b""
    while b"\r\n\r\n" not in buf:
        data = sock.recv(8192)
        if not data:
            return None, False
        buf += data
    head, _, rest = buf.partition(b"\r\n\r\n")
    lines = head.split(b"\r\n")
    if len(lines) < 2:
        return None, False
    headers = {}
    for line in lines[1:]:
        name, _, value = line.partition(b":")
        headers[name.strip().lower()] = value.strip().lower()
    if b"chunked" in headers.get(b"transfer-encoding", b""):
        return None, False
    length = headers.get(b"content-length")
    if length is None:
        return None, False
    try:
        total = int(length)
    except ValueError:
        return None, False
    if total > POOL_MAX_BODY:
        return None, False
    body = rest
    while len(body) < total:
        data = sock.recv(min(65536, total - len(body)))
        if not data:
            return None, False
        body += data
    raw = head + b"\r\n\r\n" + body
    reusable = b"close" not in headers.get(b"connection", b"")
    return raw, reusable


def handle(conn):
    try:
        while True:
            head, rest = read_head(conn)
            if head is None:
                return
            method, path, client_close, _ = parse_request(head)
            host, port = pick(path)
            # 只对「一次连接一个请求」（Connection: close）的短请求做请求级池化：
            # keep-alive 连接走纯 pipe（v1 路径），Python 每请求解析在 GIL 下反而
            # 比整块转发慢（实测 keepalive 33ms vs pipe 18ms）。
            is_short = ((host, port) == DEFAULT and method in (b"GET", b"HEAD")
                        and not rest and client_close)
            if is_short:
                upstream = pool_get(host, port)
                if upstream is None:
                    upstream = new_upstream(host, port, 5)
                try:
                    upstream.settimeout(5)
                    upstream.sendall(rewrite_head(head, b"keep-alive"))
                    raw, reusable = read_response(upstream)
                except OSError:
                    raw, reusable = None, False
                if raw is not None:
                    conn.sendall(raw)
                    if reusable:
                        pool_put(host, port, upstream)
                    else:
                        try:
                            upstream.close()
                        except OSError:
                            pass
                    if client_close:
                        return
                    continue
                # 无法界定（大文件/流式）：已读部分丢弃，回退隧道重建连接。
                try:
                    upstream.close()
                except OSError:
                    pass
            # 隧道：HLS / WHIP / WHEP / 非短路请求。
            upstream = new_upstream(host, port, 30)
            upstream.sendall(head)
            if rest:
                upstream.sendall(rest)
            threading.Thread(target=pipe, args=(upstream, conn), daemon=True).start()
            pipe(conn, upstream)
            return
    except OSError:
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def handle_raw(raw, ctx):
    try:
        raw.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    except OSError:
        pass
    try:
        tls = ctx.wrap_socket(raw, server_side=True)
    except (ssl.SSLError, OSError):
        try:
            raw.close()
        except OSError:
            pass
        return
    try:
        tls.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    except OSError:
        pass
    handle(tls)


ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(CERT, KEY)
srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", LISTEN))
srv.listen(512)
print(f"tls_proxy v2 listening {LISTEN}", flush=True)
while True:
    raw, _ = srv.accept()
    threading.Thread(target=handle_raw, args=(raw, ctx), daemon=True).start()
