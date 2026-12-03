#!/bin/bash
# 生成公网入口的自签证书（带 SAN），放持久目录 /var/tmp/douyin-tls，供 TLS 代理使用。
#
# 背景：服务器无域名，Let's Encrypt 不给 IP 证书，因此只能自签。
# 浏览器仍会提示「不安全」（自签根），但 SAN 合规、有效期 825 天，避免「无 SAN」的兼容性问题。
# 生成的私钥不入库；本脚本入库只是为了 WSL 重启后能一键重建。
set -eu
PERSIST=/var/tmp/douyin-tls
EXPECT_IP="${1:-8.148.80.173}"
mkdir -p "$PERSIST" /tmp/douyin-tls
openssl req -x509 -newkey rsa:2048 -sha256 -days 825 -nodes \
  -keyout "$PERSIST/key.pem" -out "$PERSIST/cert.pem" \
  -subj "/CN=${EXPECT_IP}" \
  -addext "subjectAltName=IP:${EXPECT_IP},IP:127.0.0.1,DNS:localhost" \
  -addext "basicConstraints=critical,CA:FALSE" \
  -addext "keyUsage=critical,digitalSignature,keyEncipherment" \
  -addext "extendedKeyUsage=serverAuth" 2>/dev/null
cp -f "$PERSIST/cert.pem" /tmp/douyin-tls/cert.pem
cp -f "$PERSIST/key.pem" /tmp/douyin-tls/key.pem
openssl x509 -in "$PERSIST/cert.pem" -noout -subject -dates -ext subjectAltName
