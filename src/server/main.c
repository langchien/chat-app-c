// Điểm vào của Server: mở TCP socket bọc TLS 1.3 (OpenSSL), chạy vòng lặp đơn
// luồng select() với non-blocking TLS handshake, quét heartbeat định kỳ và dọn
// dẹp kết nối sạch sẽ khi nhận Ctrl+C (SIGINT/SIGTERM).
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "../../include/server.h"

// Dùng volatile sig_atomic_t để đảm bảo ghi/đọc nguyên tử giữa signal handler
// và vòng lặp chính, tránh bị compiler tối ưu hóa (cache vào thanh ghi) khi
// biên dịch với -O2.
volatile sig_atomic_t g_running = 1;
SSL_CTX *g_ssl_ctx = NULL;

static void sigint_handler(int sig) {
  (void)sig;
  g_running = 0;
}

// Thúc đẩy bước bắt tay TLS 1.3 kiểu non-blocking cho 1 slot.
// Trả về true nếu handshake hoàn tất và sẵn sàng nhận lệnh ứng dụng.
static bool drive_tls_handshake(int slot) {
  ClientSession *session = &g_clients[slot];
  if (session->sockfd <= 0 || !session->ssl || session->tls_ready)
    return session->tls_ready;

  int ret = SSL_accept(session->ssl);
  if (ret == 1) {
    session->tls_ready = true;
    session->tls_want_write = false;
    session->last_active = time(NULL);
    printf("[Server] TLS established fd=%d (%s, %s)\n", session->sockfd,
           SSL_get_version(session->ssl), SSL_get_cipher_name(session->ssl));
    send_to_fd(session->sockfd,
               "%s Welcome to Chat Server! Please REGISTER or LOGIN.",
               RESP_NOTICE);
    return true;
  }

  int ssl_err = SSL_get_error(session->ssl, ret);
  if (ssl_err == SSL_ERROR_WANT_READ) {
    session->tls_want_write = false;
    return false;
  }
  if (ssl_err == SSL_ERROR_WANT_WRITE) {
    session->tls_want_write = true;
    return false;
  }

  fprintf(stderr, "[Server] TLS handshake failed on fd=%d (ssl_err=%d)\n",
          session->sockfd, ssl_err);
  tls_print_errors("SSL_accept");
  disconnect_client(slot);
  return false;
}

// Quét toàn bộ client đang kết nối để xử lý:
// - Client treo ở bước bắt tay TLS quá TLS_HANDSHAKE_TIMEOUT_SEC (15s) -> đá.
// - Client đã thiết lập TLS im lặng quá HEARTBEAT_TIMEOUT_SEC (45s) -> đá.
// - Client im lặng từ HEARTBEAT_INTERVAL_SEC (15s) trở lên -> bắn gói PING.
static void check_heartbeats(void) {
  time_t now = time(NULL);
  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (g_clients[i].sockfd <= 0)
      continue;

    double idle_sec = difftime(now, g_clients[i].last_active);

    if (!g_clients[i].tls_ready) {
      if (idle_sec >= TLS_HANDSHAKE_TIMEOUT_SEC) {
        printf("[TLS] Client fd=%d handshake timed out (%.0fs). "
               "Disconnecting.\n",
               g_clients[i].sockfd, idle_sec);
        disconnect_client(i);
      }
      continue;
    }

    if (idle_sec >= HEARTBEAT_TIMEOUT_SEC) {
      printf("[Heartbeat] Client fd=%d (%s) timed out (%.0fs idle). "
             "Disconnecting.\n",
             g_clients[i].sockfd,
             g_clients[i].is_auth ? g_clients[i].username : "unauthenticated",
             idle_sec);
      disconnect_client(i);
      continue;
    }

    if (idle_sec >= HEARTBEAT_INTERVAL_SEC && !g_clients[i].ping_pending) {
      send_to_fd(g_clients[i].sockfd, "%s", CMD_PING);
      g_clients[i].ping_pending = true;
    }
  }
}

// Tắt server an toàn: báo trước cho tất cả client đang online rồi mới đóng từng
// phiên TLS, đóng socket, giải phóng SSL_CTX và đóng SQLite.
static void graceful_shutdown(int listen_fd) {
  printf("\n[Server] Caught SIGINT – initiating graceful shutdown...\n");

  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (g_clients[i].sockfd > 0) {
      if (g_clients[i].tls_ready) {
        send_to_fd(g_clients[i].sockfd, "%s Server is shutting down. Goodbye!",
                   RESP_SERVER_SHUTDOWN);
      }
      disconnect_client(i);
    }
  }

  close(listen_fd);
  if (g_ssl_ctx) {
    SSL_CTX_free(g_ssl_ctx);
    g_ssl_ctx = NULL;
  }
  db_close();
  printf("[Server] All connections closed. Server stopped.\n");
}

int main(int argc, char *argv[]) {
  int port = DEFAULT_PORT;
  const char *cert_path = DEFAULT_TLS_CERT_PATH;
  const char *key_path = DEFAULT_TLS_KEY_PATH;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--cert") == 0 && i + 1 < argc) {
      cert_path = argv[++i];
    } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) {
      key_path = argv[++i];
    } else if (argv[i][0] != '-') {
      port = atoi(argv[i]);
      if (port <= 0 || port > 65535) {
        fprintf(stderr, "Error: Invalid port number %s\n", argv[i]);
        return EXIT_FAILURE;
      }
    } else {
      fprintf(stderr, "Usage: %s [port] [--cert <path>] [--key <path>]\n",
              argv[0]);
      return EXIT_FAILURE;
    }
  }

  // Bắt buộc bỏ qua SIGPIPE trên Linux: nếu client đóng socket ngang mà server
  // vẫn gọi SSL_write(), mặc định OS sẽ giết chết tiến trình server.
  signal(SIGPIPE, SIG_IGN);

  // Dùng sigaction thay cho signal() và KHÔNG đặt SA_RESTART để Ctrl+C đánh
  // thức select() ngay lập tức với EINTR.
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = sigint_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);

  init_sessions();
  init_file_transfers();

  g_ssl_ctx = tls_create_server_ctx(cert_path, key_path);
  if (!g_ssl_ctx) {
    fprintf(stderr,
            "[Server] Fatal: Could not initialize TLS 1.3 context "
            "(cert='%s', key='%s'). Run 'make certs' to generate dev certs.\n",
            cert_path, key_path);
    return EXIT_FAILURE;
  }

  if (db_init(DB_PATH) != 0) {
    fprintf(stderr, "[Server] Fatal: Could not initialize database %s\n",
            DB_PATH);
    SSL_CTX_free(g_ssl_ctx);
    g_ssl_ctx = NULL;
    return EXIT_FAILURE;
  }

  int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    perror("socket");
    SSL_CTX_free(g_ssl_ctx);
    db_close();
    return EXIT_FAILURE;
  }

  // Bật SO_REUSEADDR để khởi động lại server ngay lập tức không bị dính lỗi
  // EADDRINUSE do socket cũ vẫn đang nằm ở trạng thái TIME_WAIT.
  int opt = 1;
  if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
    perror("setsockopt");
    close(listen_fd);
    SSL_CTX_free(g_ssl_ctx);
    db_close();
    return EXIT_FAILURE;
  }

  struct sockaddr_in serv_addr;
  memset(&serv_addr, 0, sizeof(serv_addr));
  serv_addr.sin_family = AF_INET;
  serv_addr.sin_addr.s_addr = INADDR_ANY;
  serv_addr.sin_port = htons(port);

  if (bind(listen_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
    perror("bind");
    close(listen_fd);
    SSL_CTX_free(g_ssl_ctx);
    db_close();
    return EXIT_FAILURE;
  }

  if (listen(listen_fd, 10) < 0) {
    perror("listen");
    close(listen_fd);
    SSL_CTX_free(g_ssl_ctx);
    db_close();
    return EXIT_FAILURE;
  }

  printf("===================================================\n");
  printf("   CHAT APPLICATION SERVER v2.0 (POSIX C + TLS 1.3)\n");
  printf("   Port:                   %d\n", port);
  printf("   TLS Cert:               %s\n", cert_path);
  printf("   Max concurrent clients: %d\n", MAX_CLIENTS);
  printf("   Heartbeat interval:     %ds\n", HEARTBEAT_INTERVAL_SEC);
  printf("   Heartbeat timeout:      %ds\n", HEARTBEAT_TIMEOUT_SEC);
  printf("   Press Ctrl+C for graceful shutdown.\n");
  printf("===================================================\n");

  // Vòng lặp sự kiện chính (Event Loop)
  while (g_running) {
    fd_set read_fds;
    fd_set write_fds;
    FD_ZERO(&read_fds);
    FD_ZERO(&write_fds);
    FD_SET(listen_fd, &read_fds);
    int max_fd = listen_fd;
    bool has_write_fds = false;

    for (int i = 0; i < MAX_CLIENTS; i++) {
      if (g_clients[i].sockfd > 0) {
        if (!g_clients[i].tls_ready && g_clients[i].tls_want_write) {
          FD_SET(g_clients[i].sockfd, &write_fds);
          has_write_fds = true;
        } else {
          FD_SET(g_clients[i].sockfd, &read_fds);
        }
        if (g_clients[i].sockfd > max_fd) {
          max_fd = g_clients[i].sockfd;
        }
      }
    }

    struct timeval timeout;
    timeout.tv_sec = SELECT_TIMEOUT_SEC;
    timeout.tv_usec = 0;

    int activity = select(max_fd + 1, &read_fds,
                          has_write_fds ? &write_fds : NULL, NULL, &timeout);
    if (activity < 0) {
      if (errno == EINTR)
        continue;
      perror("select");
      break;
    }

    if (activity == 0) {
      check_heartbeats();
      continue;
    }

    check_heartbeats();

    // 1. Có client mới gọi connect() tới listen_fd
    if (FD_ISSET(listen_fd, &read_fds)) {
      struct sockaddr_in client_addr;
      socklen_t client_len = sizeof(client_addr);
      int new_fd =
          accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
      if (new_fd >= 0) {
        int slot = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
          if (g_clients[i].sockfd == 0) {
            slot = i;
            break;
          }
        }
        if (slot == -1) {
          // Không gửi plaintext vì client đang chờ TLS handshake
          close(new_fd);
          printf(
              "[Server] Rejected incoming connection: MAX_CLIENTS reached\n");
        } else {
          if (tls_set_nonblocking(new_fd) < 0) {
            perror("fcntl(O_NONBLOCK)");
            close(new_fd);
          } else {
            SSL *ssl = SSL_new(g_ssl_ctx);
            if (!ssl || SSL_set_fd(ssl, new_fd) != 1) {
              tls_print_errors("SSL_new / SSL_set_fd");
              if (ssl)
                SSL_free(ssl);
              close(new_fd);
            } else {
              g_clients[slot].sockfd = new_fd;
              g_clients[slot].ssl = ssl;
              g_clients[slot].tls_ready = false;
              g_clients[slot].tls_want_write = false;
              g_clients[slot].addr = client_addr;
              g_clients[slot].is_auth = false;
              g_clients[slot].username[0] = '\0';
              g_clients[slot].active_partner[0] = '\0';
              g_clients[slot].recv_len = 0;
              g_clients[slot].last_active = time(NULL);
              g_clients[slot].ping_pending = false;
              printf("[Server] New connection fd=%d from %s:%d (slot %d) – "
                     "starting TLS 1.3 handshake\n",
                     new_fd, inet_ntoa(client_addr.sin_addr),
                     ntohs(client_addr.sin_port), slot);
              // Thử tiến hành bước đầu tiên của TLS handshake ngay lập tức
              drive_tls_handshake(slot);
            }
          }
        }
      }
    }

    // 2. Xử lý TLS handshake đang dang dở hoặc đọc dữ liệu đã giải mã
    for (int i = 0; i < MAX_CLIENTS; i++) {
      if (g_clients[i].sockfd <= 0)
        continue;

      ClientSession *session = &g_clients[i];

      // 2a. Đang trong quá trình bắt tay TLS 1.3 non-blocking
      if (!session->tls_ready) {
        bool ready = session->tls_want_write
                         ? FD_ISSET(session->sockfd, &write_fds)
                         : FD_ISSET(session->sockfd, &read_fds);
        if (ready) {
          drive_tls_handshake(i);
        }
        continue;
      }

      // 2b. Đã hoàn tất TLS -> đọc hết dữ liệu ở kernel lẫn internal buffer
      // OpenSSL (SSL_pending) để tránh kẹt dữ liệu khi select() chờ lại.
      if (FD_ISSET(session->sockfd, &read_fds)) {
        do {
          int space_left = BUFFER_SIZE - 1 - session->recv_len;

          // Client gửi 1 dòng dài hơn 4KB mà không có '\n' -> xả bỏ buffer
          if (space_left <= 0) {
            printf("[Server] Buffer overflow for fd=%d. Resetting buffer.\n",
                   session->sockfd);
            send_to_fd(session->sockfd, "%s Message too long", RESP_ERR);
            session->recv_len = 0;
            space_left = BUFFER_SIZE - 1;
          }

          int bytes_read = SSL_read(
              session->ssl, session->recv_buf + session->recv_len, space_left);
          if (bytes_read <= 0) {
            int ssl_err = SSL_get_error(session->ssl, bytes_read);
            if (ssl_err == SSL_ERROR_WANT_READ ||
                ssl_err == SSL_ERROR_WANT_WRITE) {
              // Hết dữ liệu tạm thời trên non-blocking socket -> quay lại
              // select()
              break;
            }
            disconnect_client(i);
            break;
          }

          session->last_active = time(NULL);
          session->ping_pending = false;

          session->recv_len += bytes_read;
          session->recv_buf[session->recv_len] = '\0';

          // Xử lý chống dính gói (sticky packet) và phân mảnh (fragmentation)
          char *newline_pos;
          while ((newline_pos = memchr(session->recv_buf, '\n',
                                       session->recv_len)) != NULL) {
            size_t line_len = (size_t)(newline_pos - session->recv_buf);
            char line[BUFFER_SIZE];
            if (line_len >= sizeof(line))
              line_len = sizeof(line) - 1;
            memcpy(line, session->recv_buf, line_len);
            line[line_len] = '\0';

            if (line_len > 0 && line[line_len - 1] == '\r') {
              line[line_len - 1] = '\0';
            }

            int consumed = (int)line_len + 1;
            memmove(session->recv_buf, session->recv_buf + consumed,
                    session->recv_len - consumed);
            session->recv_len -= consumed;
            session->recv_buf[session->recv_len] = '\0';

            handle_command(session, line);

            // Nếu lệnh vừa xử lý là QUIT và đã đóng socket thì dừng ngay
            if (session->sockfd == 0)
              break;
          }
        } while (session->sockfd > 0 && session->ssl != NULL &&
                 SSL_pending(session->ssl) > 0);
      }
    }
  }

  graceful_shutdown(listen_fd);
  return EXIT_SUCCESS;
}
