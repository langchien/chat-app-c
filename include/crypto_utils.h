#ifndef CRYPTO_UTILS_H
#define CRYPTO_UTILS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Thông số chuẩn cho SHA-256 (32 byte = 64 ký tự hex) và Salt (16 byte = 32 ký
// tự hex)
#define SHA256_BLOCK_SIZE 64
#define SHA256_DIGEST_SIZE 32
#define SHA256_HEX_LEN 64
#define SALT_BYTE_LEN 16
#define SALT_HEX_LEN 32

// Trạng thái nội bộ khi băm SHA-256 dạng streaming (nhồi dữ liệu từng khúc qua
// sha256_update)
typedef struct {
  uint32_t state[8]; // 8 thanh ghi trạng thái H0..H7
  uint64_t count;    // Tổng số byte đã đưa vào (dùng cho padding ở bước cuối)
  uint8_t buffer[SHA256_BLOCK_SIZE]; // Gom đủ 64 byte thì mới chạy hàm nén
                                     // transform
} ChatSHA256Ctx;

// API SHA-256 mức thấp: init -> gọi update nhiều lần -> final
void sha256_init(ChatSHA256Ctx *ctx);
void sha256_update(ChatSHA256Ctx *ctx, const uint8_t *data, size_t len);
void sha256_final(ChatSHA256Ctx *ctx, uint8_t digest[SHA256_DIGEST_SIZE]);

// Hàm tiện ích băm nhanh mảng byte hoặc chuỗi
void sha256_hash_bytes(const uint8_t *data, size_t len,
                       uint8_t digest[SHA256_DIGEST_SIZE]);
void sha256_hash_string(const char *str, char hex_out[SHA256_HEX_LEN + 1]);
void sha256_digest_to_hex(const uint8_t digest[SHA256_DIGEST_SIZE],
                          char hex_out[SHA256_HEX_LEN + 1]);

// Sinh salt ngẫu nhiên, băm mật khẩu (SHA-256(pass + salt)) và đối chiếu kiểu
// constant-time
void generate_salt_hex(char salt_hex[SALT_HEX_LEN + 1]);
void hash_password(const char *password, const char *salt_hex,
                   char hash_hex[SHA256_HEX_LEN + 1]);
bool verify_password(const char *password, const char *salt_hex,
                     const char *expected_hash);

// Tính checksum SHA-256 cho toàn bộ file trên đĩa (đọc từng khúc 4KB để không
// tốn RAM)
int sha256_file(const char *filepath, char hex_out[SHA256_HEX_LEN + 1]);

// Mã hóa/giải mã Base64 để nhét dữ liệu nhị phân (file/ảnh) vào giao thức dạng
// text '\n'
size_t base64_encode(const unsigned char *src, size_t len, char *out,
                     size_t out_size);
size_t base64_decode(const char *src, size_t len, unsigned char *out,
                     size_t out_size);

#endif /* CRYPTO_UTILS_H */
