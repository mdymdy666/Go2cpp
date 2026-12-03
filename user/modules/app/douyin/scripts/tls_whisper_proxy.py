#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""TLS 探测代理 + WHIP 路径分流（H3）。

同一端口同时接受 HTTPS（自签证书）与明文 HTTP：
  - 首字节 0x16 按 TLS 握手处理，其余按明文 HTTP；
  - 解析每个 HTTP 请求（逐请求判断，不按连接分流，避免 keep-alive 复用串路径）；
  - 路径以 /whip/ 开头 -> 去掉 /whip 前缀转发到 MediaMTX（默认 127.0.0.1:8889）；
  - 其余请求 -> 原样转发到 douyin（127.0.0.1:30080）；
  - POST 的 SDP body、OPTIONS 预检、响应头/体全部透传；
  - WHIP 响应若缺 Access-Control-Allow-Origin 则补 *（MediaMTX 自带的 CORS 头优先）。

用法：
  python3 tls_whisper_proxy.py <listen_port> <target_host> <target_port> <cert> <key> \
      [whip_host] [whip_port]
"""

import socket
import ssl
import sys
import threading
import urllib.parse

LISTEN_PORT = int(sys.argv[1])
TARGET_HOST = sys.argv[2]
TARGET_PORT = int(sys.argv[3])
CERT = sys.argv[4]
KEY = sys.argv[5]
WHIP_HOST = sys.argv[6] if len(sys.argv) > 6 else "127.0.0.1"
WHIP_PORT = int(sys.argv[7]) if len(sys.argv) > 7 else 8889

WHIP_PREFIX = "/whip"
MAX_HEAD = 64 * 1024
MAX_BODY = 64 * 1024 * 1024
IO_TIMEOUT = 30
UPSTREAM_TIMEOUT = 10

CTX = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
CTX.load_cert_chain(CERT, KEY)


class Reader:
    """带缓冲的 socket 读取器：不预读跨越请求边界的字节。"""

    def __init__(self, sock):
        self.sock = sock
        self.buf = b""

    def read_until(self, marker):
        while marker not in self.buf:
            if len(self.buf) > MAX_HEAD:
                raise ValueError("header too large")
            chunk = self.sock.recv(65536)
            if not chunk:
                return None
            self.buf += chunk
        end = self.buf.index(marker) + len(marker)
        data, self.buf = self.buf[:end], self.buf[end:]
        return data

    def read_exact(self, size):
        while len(self.buf) < size:
            chunk = self.sock.recv(min(65536, size - len(self.buf)))
            if not chunk:
                raise EOFError("unexpected EOF")
            self.buf += chunk
        data, self.buf = self.buf[:size], self.buf[size:]
        return data

    def read_to_eof(self):
        chunks = [self.buf]
        self.buf = b""
        while True:
            chunk = self.sock.recv(65536)
            if not chunk:
                break
            chunks.append(chunk)
        return b"".join(chunks)


def header_value(headers, name):
    low = name.lower()
    for key, value in headers:
        if key.lower() == low:
            return value
    return None


def parse_headers(raw):
    lines = raw.split(b"\r\n")
    headers = []
    for line in lines:
        if not line:
            continue
        key, sep, value = line.partition(b":")
        if not sep:
            raise ValueError("bad header")
        headers.append((key.decode("latin-1").strip(),
                        value.decode("latin-1").strip()))
    return headers


def read_chunked_body(reader):
    """解码 chunked 请求体；返回纯 body 字节（转发时改用 Content-Length）。"""
    chunks = []
    total = 0
    while True:
        line = reader.read_until(b"\r\n")
        if line is None:
            raise EOFError("chunked body truncated")
        try:
            size = int(line[:-2].split(b";")[0].strip(), 16)
        except ValueError:
            raise ValueError("bad chunk size")
        if size == 0:
            # 丢弃 trailer，直到空行
            while True:
                trailer = reader.read_until(b"\r\n")
                if trailer is None or trailer == b"\r\n":
                    return b"".join(chunks)
        total += size
        if total > MAX_BODY:
            raise ValueError("body too large")
        chunks.append(reader.read_exact(size))
        reader.read_exact(2)  # 每个 chunk 末尾 CRLF


def read_request(reader):
    raw = reader.read_until(b"\r\n\r\n")
    if raw is None:
        return None
    head = raw[:-4]
    lines = head.split(b"\r\n", 1)
    try:
        method, target, version = lines[0].decode("latin-1").split(" ")
    except ValueError:
        raise ValueError("bad request line")
    headers = parse_headers(lines[1] if len(lines) > 1 else b"")
    body = b""
    te = header_value(headers, "transfer-encoding")
    if te and "chunked" in te.lower():
        body = read_chunked_body(reader)
    else:
        cl = header_value(headers, "content-length")
        if cl:
            try:
                size = int(cl)
            except ValueError:
                raise ValueError("bad content-length")
            if size < 0 or size > MAX_BODY:
                raise ValueError("body too large")
            body = reader.read_exact(size) if size else b""
    return method, target, version, headers, body


def read_response(reader, method):
    """读取完整上游响应；返回 (status_line, headers, body, delimited)。"""
    while True:
        raw = reader.read_until(b"\r\n\r\n")
        if raw is None:
            raise EOFError("upstream closed before response")
        head = raw[:-4]
        lines = head.split(b"\r\n", 1)
        status_line = lines[0].decode("latin-1")
        parts = status_line.split(" ", 2)
        if len(parts) < 2:
            raise ValueError("bad status line")
        try:
            status = int(parts[1])
        except ValueError:
            raise ValueError("bad status code")
        headers = parse_headers(lines[1] if len(lines) > 1 else b"")
        if 100 <= status < 200 and status != 101:
            continue  # 跳过 1xx 中间响应，继续读最终响应
        break

    no_body = method == "HEAD" or status in (204, 304) or 100 <= status < 200
    te = header_value(headers, "transfer-encoding")
    if no_body:
        return status_line, headers, b"", True
    if te and "chunked" in te.lower():
        body = read_chunked_raw(reader)
        return status_line, headers, body, True
    cl = header_value(headers, "content-length")
    if cl is not None:
        try:
            size = int(cl)
        except ValueError:
            raise ValueError("bad upstream content-length")
        body = reader.read_exact(size) if size else b""
        return status_line, headers, body, True
    # 无长度：读到 EOF 才能确定边界，客户端侧必须 close。
    return status_line, headers, reader.read_to_eof(), False


def read_chunked_raw(reader):
    """原样保留 chunked 编码（含 0 chunk / trailer），供客户端直接解析。"""
    raw = bytearray()
    while True:
        line = reader.read_until(b"\r\n")
        if line is None:
            raise EOFError("upstream chunked truncated")
        raw += line
        try:
            size = int(line[:-2].split(b";")[0].strip(), 16)
        except ValueError:
            raise ValueError("bad upstream chunk size")
        if size == 0:
            while True:
                trailer = reader.read_until(b"\r\n")
                if trailer is None:
                    return bytes(raw)
                raw += trailer
                if trailer == b"\r\n":
                    return bytes(raw)
        raw += reader.read_exact(size)
        raw += reader.read_exact(2)


def route(target):
    """返回 (host, port, upstream_target, is_whip)。"""
    parts = urllib.parse.urlsplit(target)
    path = parts.path or "/"
    if path.startswith(WHIP_PREFIX + "/"):
        upstream_path = path[len(WHIP_PREFIX):] or "/"
        if parts.query:
            upstream_path += "?" + parts.query
        return WHIP_HOST, WHIP_PORT, upstream_path, True
    return TARGET_HOST, TARGET_PORT, target, False


def build_request(method, target, version, headers, body):
    lines = [f"{method} {target} {version}"]
    for key, value in headers:
        low = key.lower()
        if low in ("connection", "keep-alive", "proxy-connection", "transfer-encoding"):
            continue
        if low == "content-length":
            continue
        lines.append(f"{key}: {value}")
    if body:
        lines.append(f"Content-Length: {len(body)}")
    lines.append("Connection: close")
    return ("\r\n".join(lines) + "\r\n\r\n").encode("latin-1") + body


def wants_keep_alive(headers):
    """HTTP/1.1 默认 keep-alive；显式 Connection: close 才关闭。"""
    return "close" not in (header_value(headers, "connection") or "").lower()


def send_all(conn, data):
    conn.sendall(data)


def send_error(conn, status, reason, message):
    body = message.encode("utf-8")
    head = (f"HTTP/1.1 {status} {reason}\r\n"
            "Content-Type: text/plain; charset=utf-8\r\n"
            f"Content-Length: {len(body)}\r\n"
            "Connection: close\r\n\r\n").encode("latin-1")
    try:
        send_all(conn, head + body)
    except OSError:
        pass


def send_options_cors(conn):
    head = ("HTTP/1.1 204 No Content\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Methods: POST, OPTIONS\r\n"
            "Access-Control-Allow-Headers: Content-Type\r\n"
            "Access-Control-Max-Age: 86400\r\n"
            "Content-Length: 0\r\n"
            "Connection: keep-alive\r\n\r\n").encode("latin-1")
    send_all(conn, head)


def write_response(conn, status_line, headers, body, is_whip, keep_alive, delimited):
    out = [status_line]
    has_acao = False
    for key, value in headers:
        low = key.lower()
        if low in ("connection", "keep-alive", "proxy-connection"):
            continue
        if low == "access-control-allow-origin":
            has_acao = True
        out.append(f"{key}: {value}")
    if is_whip and not has_acao:
        out.append("Access-Control-Allow-Origin: *")
    if is_whip:
        out.append("Access-Control-Expose-Headers: Link, Location")
    if keep_alive and delimited:
        out.append("Connection: keep-alive")
    else:
        out.append("Connection: close")
    raw = ("\r\n".join(out) + "\r\n\r\n").encode("latin-1") + body
    send_all(conn, raw)


def handle(conn, addr):
    upstream = None
    try:
        conn.settimeout(IO_TIMEOUT)
        first = conn.recv(1, socket.MSG_PEEK)
        if not first:
            return
        if first[0] == 0x16:
            conn = CTX.wrap_socket(conn, server_side=True)
            conn.settimeout(IO_TIMEOUT)
        reader = Reader(conn)
        while True:
            try:
                req = read_request(reader)
            except ValueError as exc:
                send_error(conn, 400, "Bad Request", f"bad request: {exc}")
                return
            if req is None:
                return
            method, target, version, headers, body = req
            host, port, upstream_target, is_whip = route(target)

            if is_whip and method == "OPTIONS":
                send_options_cors(conn)
                print(f"{addr[0]}:{addr[1]} OPTIONS {target} -> local 204", flush=True)
                continue

            keep_alive = version == "HTTP/1.1" and wants_keep_alive(headers)
            upstream = socket.create_connection((host, port), timeout=UPSTREAM_TIMEOUT)
            upstream.settimeout(IO_TIMEOUT)
            upstream.sendall(build_request(method, upstream_target, version, headers, body))
            ureader = Reader(upstream)
            status_line, resp_headers, resp_body, delimited = read_response(ureader, method)
            status = status_line.split(" ", 2)[1]
            print(f"{addr[0]}:{addr[1]} {method} {target} -> {host}:{port}"
                  f"{upstream_target} {status}", flush=True)
            write_response(conn, status_line, resp_headers, resp_body,
                           is_whip, keep_alive, delimited)
            upstream.close()
            upstream = None
            if not keep_alive or not delimited:
                return
    except (ssl.SSLError, ConnectionError, EOFError, OSError, ValueError):
        pass
    except Exception as exc:  # 防御性兜底：单连接异常不能拖垮监听循环
        print(f"{addr[0]}:{addr[1]} proxy error: {exc!r}", flush=True)
    finally:
        for sock in (upstream, conn):
            try:
                if sock is not None:
                    sock.close()
            except OSError:
                pass


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", LISTEN_PORT))
    srv.listen(128)
    print(f"tls_proxy listening {LISTEN_PORT} -> {TARGET_HOST}:{TARGET_PORT}"
          f" (whip /{WHIP_PREFIX}/ -> {WHIP_HOST}:{WHIP_PORT})", flush=True)
    while True:
        conn, addr = srv.accept()
        threading.Thread(target=handle, args=(conn, addr), daemon=True).start()


if __name__ == "__main__":
    main()
