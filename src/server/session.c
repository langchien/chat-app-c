// Quản lý danh sách phiên kết nối (ClientSession), gửi gói tin theo dòng qua
// kênh TLS 1.3, phát sóng trạng thái online/offline và dọn dẹp tài nguyên sạch
// sẽ khi client ngắt kết nối.
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../../include/server.h"

ClientSession g_clients[MAX_CLIENTS];
Group g_groups[MAX_GROUPS];

void init_sessions(void) {
  memset(g_clients, 0, sizeof(g_clients));
  memset(g_groups, 0, sizeof(g_groups));
}

ClientSession *find_client_by_name(const char *username) {
  if (!username || strlen(username) == 0)
    return NULL;
  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (g_clients[i].sockfd > 0 && g_clients[i].is_auth &&
        strcmp(g_clients[i].username, username) == 0) {
      return &g_clients[i];
    }
  }
  return NULL;
}

ClientSession *find_client_by_fd(int fd) {
  if (fd <= 0)
    return NULL;
  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (g_clients[i].sockfd == fd) {
      return &g_clients[i];
    }
  }
  return NULL;
}

// Format chuỗi giống printf, tự động gắn '\n' ở cuối (đúng chuẩn framing của
// giao thức) rồi đẩy qua kênh mã hóa TLS 1.3 của phiên tương ứng với fd.
void send_to_fd(int fd, const char *fmt, ...) {
  if (fd <= 0)
    return;

  ClientSession *session = find_client_by_fd(fd);
  if (!session || !session->ssl || !session->tls_ready)
    return;

  char buf[BUFFER_SIZE];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf) - 2, fmt, args);
  va_end(args);

  size_t len = strlen(buf);
  if (len == 0 || buf[len - 1] != '\n') {
    buf[len++] = '\n';
    buf[len] = '\0';
  }

  tls_write_all(session->ssl, buf, len);
}

// Báo cho tất cả user đã đăng nhập khác (trừ exclude_fd) biết một user vừa
// online hoặc offline
void broadcast_presence(const char *username, bool online, int exclude_fd) {
  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (g_clients[i].sockfd > 0 && g_clients[i].is_auth &&
        g_clients[i].sockfd != exclude_fd) {
      if (online) {
        send_to_fd(g_clients[i].sockfd, "%s %s", EVENT_ONLINE, username);
      } else {
        send_to_fd(g_clients[i].sockfd, "%s %s", EVENT_OFFLINE, username);
      }
    }
  }
}

// Gom toàn bộ logic dọn dẹp 1 client về một chỗ để tránh rò rỉ bộ nhớ OpenSSL
// (SSL*), rò rỉ file descriptor (FD leak) hoặc để sót trạng thái "ma".
void disconnect_client(int index) {
  ClientSession *session = &g_clients[index];
  if (session->sockfd <= 0)
    return;

  printf("[Server] Client fd=%d disconnected (%s)\n", session->sockfd,
         session->is_auth ? session->username : "unauthenticated");

  if (session->is_auth) {
    db_update_last_seen(session->username);

    // 1. Báo cho đối phương đang mở chế độ /chat 1-1 biết người này đã rớt mạng
    if (strlen(session->active_partner) > 0) {
      ClientSession *partner = find_client_by_name(session->active_partner);
      if (partner) {
        send_to_fd(partner->sockfd, "%s User '%s' has disconnected.",
                   RESP_NOTICE, session->username);
        if (strcmp(partner->active_partner, session->username) == 0) {
          partner->active_partner[0] = '\0';
        }
      }
      session->active_partner[0] = '\0';
    }

    // Quét thêm trường hợp một chiều: người khác mở /chat tới user này nhưng
    // user này không mở ngược lại
    for (int i = 0; i < MAX_CLIENTS; i++) {
      if (i != index && g_clients[i].sockfd > 0 && g_clients[i].is_auth) {
        if (strcmp(g_clients[i].active_partner, session->username) == 0) {
          send_to_fd(g_clients[i].sockfd, "%s User '%s' has disconnected.",
                     RESP_NOTICE, session->username);
          g_clients[i].active_partner[0] = '\0';
        }
      }
    }

    // 2. Rút khỏi các nhóm trên RAM và báo LEAVE cho thành viên còn lại
    remove_client_from_all_groups(session->username);

    // 3. Hủy các phiên truyền file dang dở để đối phương không chờ mãi
    cleanup_user_file_transfers(session->username);

    // 4. Cập nhật sidebar online cho mọi client khác
    broadcast_presence(session->username, false, session->sockfd);
  }

  // Đóng kênh TLS sạch sẽ và giải phóng SSL* trước khi đóng socket
  if (session->ssl) {
    if (session->tls_ready) {
      SSL_shutdown(session->ssl);
    }
    SSL_free(session->ssl);
    session->ssl = NULL;
  }

  // Đóng socket và trả slot về 0 để accept() có thể tái sử dụng
  close(session->sockfd);
  session->sockfd = 0;
  session->tls_ready = false;
  session->tls_want_write = false;
  session->is_auth = false;
  session->username[0] = '\0';
  session->active_partner[0] = '\0';
  session->recv_len = 0;
  session->last_active = 0;
  session->ping_pending = false;
}
