#ifndef SERVER_H
#define SERVER_H

#include "crypto_utils.h"
#include "database.h"
#include "protocol.h"
#include "tls_utils.h"
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <time.h>

// Mỗi slot ứng với một kết nối TCP+TLS của client (sockfd == 0 nghĩa là slot
// đang trống). Có recv_buf riêng để gom dữ liệu phân mảnh từ luồng TLS/TCP cho
// đến khi gặp '\n'.
typedef struct {
  int sockfd;
  SSL *ssl;            // Phiên OpenSSL TLS 1.3 gắn với sockfd
  bool tls_ready;      // true sau khi SSL_accept() hoàn tất
  bool tls_want_write; // true khi handshake non-blocking cần đợi write_fds
  struct sockaddr_in addr;
  bool is_auth;
  char username[MAX_NAME_LEN];
  char active_partner[MAX_NAME_LEN]; // Lưu tên người đang chat 1-1 qua lệnh
                                     // /chat
  char recv_buf[BUFFER_SIZE];
  int recv_len;

  // Theo dõi trạng thái sống của kết nối cho cơ chế Heartbeat & TLS timeout
  time_t last_active; // Thời điểm nhận byte cuối cùng từ client này
  bool ping_pending;  // Đã bắn PING đi và đang chờ client trả lời PONG
} ClientSession;

// Nhóm chat được giữ trên RAM để định tuyến nhanh, đồng bộ xuống SQLite khi có
// thay đổi
typedef struct {
  char name[MAX_GROUP_NAME];
  bool in_use;
  char members[MAX_GROUP_MEMBERS][MAX_NAME_LEN];
  int member_count;
} Group;

// Trạng thái một phiên truyền file/ảnh đang chạy (server chỉ relay chunk chứ
// không lưu file lên RAM)
typedef struct {
  bool in_use;
  char transfer_id[MAX_TRANSFER_ID_LEN];
  char sender[MAX_NAME_LEN];
  char target[MAX_NAME_LEN];
  bool is_group;
  char filename[MAX_FILENAME_LEN];
  long filesize;
  char sha256[SHA256_HEX_LEN + 1];
  bool is_image;
  int total_chunks;
  int received_chunks;
  time_t started_at;
} FileTransferSession;

#define MAX_FILE_TRANSFERS 64

// Trạng thái toàn cục của server (khởi tạo ở session.c, file_transfer.c và
// main.c)
extern ClientSession g_clients[MAX_CLIENTS];
extern Group g_groups[MAX_GROUPS];
extern FileTransferSession g_file_transfers[MAX_FILE_TRANSFERS];
extern SSL_CTX *g_ssl_ctx;
extern volatile sig_atomic_t
    g_running; // Cờ dừng vòng lặp chính an toàn khi nhận SIGINT/SIGTERM

// Quản lý phiên & kết nối (session.c)
void init_sessions(void);
ClientSession *find_client_by_name(const char *username);
ClientSession *find_client_by_fd(int fd);
void send_to_fd(int fd, const char *fmt, ...);
void broadcast_presence(const char *username, bool online, int exclude_fd);
void disconnect_client(int index);

// Phân tích và điều hướng lệnh từ client (router.c)
void handle_command(ClientSession *session, char *cmd_line);

// Quản lý phiên truyền file/ảnh (file_transfer.c)
void init_file_transfers(void);
FileTransferSession *find_file_transfer(const char *transfer_id);
FileTransferSession *create_file_transfer(const char *sender,
                                          const char *target, bool is_group,
                                          const char *filename, long filesize,
                                          const char *sha256, bool is_image);
void remove_file_transfer(const char *transfer_id);
void handle_file_init(ClientSession *session, char *args);
void handle_file_chunk(ClientSession *session, char *args);
void handle_file_end(ClientSession *session, char *args);
void cleanup_user_file_transfers(const char *username);

// Wrapper gọi sang lớp SQLite (database.h)
static inline bool user_exists(const char *user) {
  return db_user_exists(user);
}

static inline bool authenticate_user(const char *user, const char *pass) {
  return db_authenticate_user(user, pass);
}

// Thao tác trên mảng nhóm trong RAM (định nghĩa ở router.c)
Group *find_group(const char *name);
Group *find_or_create_group(const char *name);
bool is_group_member(Group *grp, const char *username);
bool add_to_group(Group *grp, const char *username);
bool remove_from_group(Group *grp, const char *username);
void remove_client_from_all_groups(const char *username);

// Tiện ích xử lý chuỗi chung (protocol.c)
void safe_copy(char *dst, const char *src, size_t dst_size);
char *trim_whitespace(char *str);

#endif /* SERVER_H */
