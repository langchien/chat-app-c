#!/usr/bin/env bash
# ============================================================
# scripts/gen_certs.sh
# Tạo cặp chứng chỉ tự ký (Self-Signed) cho môi trường dev/test
# hỗ trợ xác thực SAN cho cả localhost và 127.0.0.1 trên TLS 1.3
# ============================================================

set -eu

CERT_DIR="${1:-certs}"
CERT_FILE="${CERT_DIR}/server.crt"
KEY_FILE="${CERT_DIR}/server.key"

mkdir -p "$CERT_DIR"

if ! command -v openssl >/dev/null 2>&1; then
  echo "[Error] openssl chưa được cài đặt. Cài đặt bằng: sudo apt-get install openssl libssl-dev" >&2
  exit 1
fi

openssl req -x509 -newkey rsa:2048 -nodes \
  -keyout "$KEY_FILE" \
  -out "$CERT_FILE" \
  -days 365 \
  -subj "/CN=localhost" \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"

chmod 600 "$KEY_FILE"
chmod 644 "$CERT_FILE"

echo "[TLS] Đã tạo chứng chỉ thành công:"
echo "  - Certificate: $CERT_FILE"
echo "  - Private Key: $KEY_FILE"
