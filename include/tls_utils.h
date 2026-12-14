#ifndef TLS_UTILS_H
#define TLS_UTILS_H

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

// Đường dẫn mặc định tới chứng chỉ TLS 1.3 (tạo bằng ./scripts/gen_certs.sh)
#define DEFAULT_TLS_CERT_PATH "certs/server.crt"
#define DEFAULT_TLS_KEY_PATH "certs/server.key"
#define DEFAULT_TLS_CA_PATH "certs/server.crt"

// Giới hạn thời gian hoàn tất bắt tay TLS ở server để chống tấn công Slowloris
#define TLS_HANDSHAKE_TIMEOUT_SEC 15

// Khởi tạo SSL_CTX ép chuẩn TLS 1.3 cho Server và Client
SSL_CTX *tls_create_server_ctx(const char *cert_path, const char *key_path);
SSL_CTX *tls_create_client_ctx(const char *ca_cert_path);

// Cấu hình xác thực hostname/IP (và SNI cho tên miền) chống tấn công MITM
bool tls_configure_client_hostname(SSL *ssl, const char *host_or_ip);

// Chuyển file descriptor sang chế độ non-blocking (O_NONBLOCK)
int tls_set_nonblocking(int fd);

// Ghi toàn bộ len byte qua kênh TLS (tự xử lý partial write và WANT_READ/WRITE)
ssize_t tls_write_all(SSL *ssl, const void *buf, size_t len);

// In chi tiết hàng đợi lỗi OpenSSL ra stderr
void tls_print_errors(const char *context);

#endif /* TLS_UTILS_H */
