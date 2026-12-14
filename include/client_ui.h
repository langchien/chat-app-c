#ifndef CLIENT_UI_H
#define CLIENT_UI_H

#include "crypto_utils.h"
#include "protocol.h"
#include "tls_utils.h"
#include <stdbool.h>
#include <stdio.h>

// Mã màu ANSI VT100 dùng để tô màu chữ trên terminal Linux
#define COLOR_RESET "\033[0m"
#define COLOR_BOLD "\033[1m"
#define COLOR_RED "\033[31m"
#define COLOR_GREEN "\033[32m"
#define COLOR_YELLOW "\033[33m"
#define COLOR_BLUE "\033[34m"
#define COLOR_MAGENTA "\033[35m"
#define COLOR_CYAN "\033[36m"
#define COLOR_WHITE "\033[37m"

// Trạng thái phiên làm việc & kênh TLS 1.3 hiện tại ở phía client
extern int g_sockfd;
extern SSL *g_ssl;
extern SSL_CTX *g_ssl_ctx;
extern char g_username[MAX_NAME_LEN];
extern char g_chat_partner[MAX_NAME_LEN];
extern bool g_logged_in;
extern bool g_tui_enabled;

// Các giới hạn lưu trữ tạm trên RAM cho giao diện TUI
#define MAX_CHAT_HISTORY 500
#define MAX_ONLINE_USERS 128
#define MAX_GROUPS_TRACK 64

// Điều khiển giao diện TUI (vẽ khung, cuộn lịch sử, đọc từng phím không chặn)
void ui_init(bool force_tui);
void ui_cleanup(void);
void ui_add_message(const char *msg);
void ui_add_message_fmt(const char *fmt, ...);
void ui_update_online_users(const char *user_list_str);
void ui_add_online_user(const char *username);
void ui_remove_online_user(const char *username);
void ui_update_groups(const char *group_list_str);
void ui_add_group(const char *groupname);
void ui_remove_group(const char *groupname);
void ui_update_status(void);
void ui_redraw_all(void);
void ui_process_key(void);
void ui_scroll_up(int lines);
void ui_scroll_down(int lines);

// Xử lý dòng lệnh từ server và input người dùng (chạy được cho cả TUI lẫn chế
// độ --raw)
void print_prompt(void);
void show_help(void);
void handle_server_line(char *line);
void handle_user_input(char *raw_input);

// Gửi lệnh lên server & đóng kết nối TLS sạch sẽ (net_handler.c)
void send_to_server(const char *cmd);
void client_close_connection(void);

// Phiên gửi file bất đồng bộ: mỗi vòng select() thấy socket sẵn sàng ghi thì
// đọc tiếp 1 chunk từ fp gửi đi
typedef struct {
  bool active;
  char transfer_id[MAX_TRANSFER_ID_LEN];
  char target[MAX_NAME_LEN];
  char filepath[256];
  char filename[MAX_FILENAME_LEN];
  FILE *fp;
  long filesize;
  long bytes_sent;
  int seq_num;
  int chunk_size;
  char sha256[SHA256_HEX_LEN + 1];
  bool is_image;
} FileSendJob;

// Phiên nhận file: ghi tạm vào file .part, khớp SHA-256 mới đổi tên sang
// filepath_final
typedef struct {
  bool active;
  char transfer_id[MAX_TRANSFER_ID_LEN];
  char sender[MAX_NAME_LEN];
  char filename[MAX_FILENAME_LEN];
  char filepath_part[256];
  char filepath_final[256];
  FILE *fp;
  long expected_size;
  long received_bytes;
  int seq_num;
  char expected_sha256[SHA256_HEX_LEN + 1];
  bool is_image;
} FileRecvJob;

extern FileSendJob g_send_job;
extern FileRecvJob g_recv_job;

void start_file_send(const char *target, const char *filepath, bool is_image);
void send_next_file_chunk(void);
void on_file_ready(const char *transfer_id, int chunk_size);
void on_file_incoming(const char *transfer_id, const char *sender,
                      const char *filename, long filesize, const char *sha256,
                      bool is_image);
void on_file_chunk(const char *transfer_id, int seq_num, const char *b64_data);
void on_file_done(const char *transfer_id, const char *sha256);
void render_terminal_image(const char *filepath);

#endif /* CLIENT_UI_H */
