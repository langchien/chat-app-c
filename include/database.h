#ifndef DATABASE_H
#define DATABASE_H

#include "protocol.h"
#include <sqlite3.h>
#include <stdbool.h>

#define DB_DEFAULT_PATH "storage/chat_server.db"

// Con trỏ kết nối SQLite3 dùng chung toàn server (chỉ chạy đơn luồng nên không
// cần mutex)
extern sqlite3 *g_db;

// Khởi tạo / đóng kết nối DB
int db_init(const char *db_path);
void db_close(void);

// Quản lý tài khoản & đăng nhập (toàn bộ dùng Prepared Statement để chặn SQL
// Injection)
bool db_user_exists(const char *username);
int db_register_user(const char *username, const char *password);
bool db_authenticate_user(const char *username, const char *password);
void db_update_last_seen(const char *username);

// Tự tạo vài tài khoản mẫu lúc chạy thử (alice, bob, charlie, david / 123456)
void db_seed_sample_users(void);

// Cấu trúc hứng dữ liệu khi truy vấn lịch sử chat hoặc tin nhắn offline từ
// SQLite
typedef struct {
  int id;
  char sender[MAX_NAME_LEN];
  char receiver[MAX_NAME_LEN];
  char group_name[MAX_GROUP_NAME];
  char content[MAX_MSG_LEN];
  char timestamp[32];
} MessageRecord;

int db_save_message(const char *sender, const char *receiver,
                    const char *group_name, const char *content,
                    const char *msg_type, int is_delivered);
int db_get_history_1on1(const char *user1, const char *user2, int limit,
                        MessageRecord *records, int max_records);
int db_get_history_group(const char *group_name, int limit,
                         MessageRecord *records, int max_records);
int db_get_offline_messages(const char *username, MessageRecord *records,
                            int max_records);
int db_mark_messages_delivered(const char *username);

// Lưu trữ nhóm và thành viên xuống DB để khởi động lại server không bị mất nhóm
int db_create_group(const char *group_name);
bool db_group_exists(const char *group_name);
int db_add_group_member(const char *group_name, const char *username);
int db_remove_group_member(const char *group_name, const char *username);
bool db_is_group_member(const char *group_name, const char *username);
int db_get_groups(char *out_buf, size_t buf_size);
int db_get_group_members(const char *group_name, char *out_buf,
                         size_t buf_size);
int db_load_groups_to_memory(void);

#endif /* DATABASE_H */
