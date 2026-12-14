// Tiện ích bọc OpenSSL TLS 1.3 dùng chung cho cả Server và Client:
// - Ép tối thiểu TLS 1.3 (TLS1_3_VERSION) với Perfect Forward Secrecy.
// - Xác thực chứng chỉ và hostname/IP ở phía Client để chống tấn công MITM.
// - Hỗ trợ ghi đủ byte (tls_write_all) tương thích với non-blocking socket.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/x509v3.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "../../include/tls_utils.h"

void tls_print_errors(const char *context) {
  if (context && context[0] != '\0') {
    fprintf(stderr, "[TLS Error] %s:\n", context);
  }
  ERR_print_errors_fp(stderr);
}

SSL_CTX *tls_create_server_ctx(const char *cert_path, const char *key_path) {
  if (!cert_path || !key_path)
    return NULL;

  SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
  if (!ctx) {
    tls_print_errors("SSL_CTX_new(TLS_server_method) failed");
    return NULL;
  }

  // Ép buộc TLS 1.3 trở lên, loại bỏ hoàn toàn các phiên bản cũ hơn
  if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1) {
    tls_print_errors("SSL_CTX_set_min_proto_version(TLS1_3_VERSION) failed");
    SSL_CTX_free(ctx);
    return NULL;
  }

  // Cho phép partial write và buffer di động khi làm việc với non-blocking I/O
  SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE |
                            SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

  if (SSL_CTX_use_certificate_chain_file(ctx, cert_path) != 1) {
    fprintf(stderr, "[TLS Error] Failed to load server certificate: %s\n",
            cert_path);
    tls_print_errors("SSL_CTX_use_certificate_chain_file");
    SSL_CTX_free(ctx);
    return NULL;
  }

  if (SSL_CTX_use_PrivateKey_file(ctx, key_path, SSL_FILETYPE_PEM) != 1) {
    fprintf(stderr, "[TLS Error] Failed to load server private key: %s\n",
            key_path);
    tls_print_errors("SSL_CTX_use_PrivateKey_file");
    SSL_CTX_free(ctx);
    return NULL;
  }

  if (SSL_CTX_check_private_key(ctx) != 1) {
    tls_print_errors("Server private key does not match certificate");
    SSL_CTX_free(ctx);
    return NULL;
  }

  return ctx;
}

SSL_CTX *tls_create_client_ctx(const char *ca_cert_path) {
  if (!ca_cert_path)
    return NULL;

  SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
  if (!ctx) {
    tls_print_errors("SSL_CTX_new(TLS_client_method) failed");
    return NULL;
  }

  if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1) {
    tls_print_errors("SSL_CTX_set_min_proto_version(TLS1_3_VERSION) failed");
    SSL_CTX_free(ctx);
    return NULL;
  }

  SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE |
                            SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

  // Bắt buộc xác thực chứng chỉ server để ngăn chặn tấn công MITM
  SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

  if (SSL_CTX_load_verify_locations(ctx, ca_cert_path, NULL) != 1) {
    fprintf(stderr, "[TLS Error] Failed to load CA certificate: %s\n",
            ca_cert_path);
    tls_print_errors("SSL_CTX_load_verify_locations");
    SSL_CTX_free(ctx);
    return NULL;
  }

  return ctx;
}

bool tls_configure_client_hostname(SSL *ssl, const char *host_or_ip) {
  if (!ssl || !host_or_ip || host_or_ip[0] == '\0')
    return false;

  X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
  if (!param)
    return false;

  struct in_addr ipv4;
  struct in6_addr ipv6;
  bool is_ip = (inet_pton(AF_INET, host_or_ip, &ipv4) == 1) ||
               (inet_pton(AF_INET6, host_or_ip, &ipv6) == 1);

  if (is_ip) {
    // Kiểm tra khớp IP trong Subject Alternative Name (SAN) của chứng chỉ
    return X509_VERIFY_PARAM_set1_ip_asc(param, host_or_ip) == 1;
  }

  // Với tên miền: gửi SNI (RFC 6066) và kiểm tra khớp DNS SAN/CN
  if (SSL_set_tlsext_host_name(ssl, host_or_ip) != 1)
    return false;
  return X509_VERIFY_PARAM_set1_host(param, host_or_ip, 0) == 1;
}

int tls_set_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0)
    return -1;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

ssize_t tls_write_all(SSL *ssl, const void *buf, size_t len) {
  if (!ssl || !buf)
    return -1;
  if (len == 0)
    return 0;

  const unsigned char *ptr = (const unsigned char *)buf;
  size_t total_sent = 0;
  int fd = SSL_get_fd(ssl);

  while (total_sent < len) {
    size_t remaining = len - total_sent;
    int chunk = (remaining > (size_t)INT_MAX) ? INT_MAX : (int)remaining;

    int written = SSL_write(ssl, ptr + total_sent, chunk);
    if (written > 0) {
      total_sent += (size_t)written;
      continue;
    }

    int ssl_err = SSL_get_error(ssl, written);
    if (ssl_err == SSL_ERROR_WANT_WRITE || ssl_err == SSL_ERROR_WANT_READ) {
      if (fd < 0)
        return -1;

      fd_set fds;
      FD_ZERO(&fds);
      FD_SET(fd, &fds);

      struct timeval tv;
      tv.tv_sec = 5;
      tv.tv_usec = 0;

      int ready = (ssl_err == SSL_ERROR_WANT_WRITE)
                      ? select(fd + 1, NULL, &fds, NULL, &tv)
                      : select(fd + 1, &fds, NULL, NULL, &tv);
      if (ready < 0 && errno == EINTR)
        continue;
      if (ready <= 0)
        return -1;
      continue;
    }

    return -1;
  }

  return (ssize_t)total_sent;
}
