// Điểm vào của Client: kết nối TCP bọc TLS 1.3 (OpenSSL) tới server rồi chạy
// vòng lặp select() lắng nghe đồng thời cả bàn phím (STDIN_FILENO) lẫn socket
// mạng (g_sockfd) mà không cần tạo thêm thread phụ.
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
#include <unistd.h>

#include "../../include/client_ui.h"
#include "../../include/protocol.h"

int g_sockfd = -1;
SSL *g_ssl = NULL;
SSL_CTX *g_ssl_ctx = NULL;
char g_username[MAX_NAME_LEN] = "";
char g_chat_partner[MAX_NAME_LEN] = "";
bool g_logged_in = false;

int main(int argc, char *argv[]) {
  char server_ip[64] = "127.0.0.1";
  int port = DEFAULT_PORT;
  const char *ca_path = DEFAULT_TLS_CA_PATH;
  bool force_raw = false;
  int positional_idx = 0;

  // Cho phép truyền cờ --raw / --simple-cli / --headless và --ca <path>
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--raw") == 0 || strcmp(argv[i], "--simple-cli") == 0 ||
        strcmp(argv[i], "--headless") == 0) {
      force_raw = true;
    } else if (strcmp(argv[i], "--ca") == 0 && i + 1 < argc) {
      ca_path = argv[++i];
    } else if (argv[i][0] != '-') {
      if (positional_idx == 0) {
        safe_copy(server_ip, argv[i], sizeof(server_ip));
        positional_idx++;
      } else if (positional_idx == 1) {
        port = atoi(argv[i]);
        if (port <= 0 || port > 65535) {
          fprintf(stderr, "Port không hợp lệ: %s\n", argv[i]);
          return EXIT_FAILURE;
        }
        positional_idx++;
      }
    } else {
      fprintf(stderr,
              "Usage: %s [server_ip] [port] [--ca <cert_path>] [--raw]\n",
              argv[0]);
      return EXIT_FAILURE;
    }
  }

  // Tránh bị crash đột ngột nếu server tắt ngang lúc client đang gọi SSL_write
  signal(SIGPIPE, SIG_IGN);

  g_ssl_ctx = tls_create_client_ctx(ca_path);
  if (!g_ssl_ctx) {
    fprintf(stderr,
            "Không thể khởi tạo TLS 1.3 client context (CA='%s'). Hãy đảm bảo "
            "chứng chỉ tồn tại hoặc truyền --ca <path>.\n",
            ca_path);
    return EXIT_FAILURE;
  }

  g_sockfd = socket(AF_INET, SOCK_STREAM, 0);
  if (g_sockfd < 0) {
    perror("socket");
    client_close_connection();
    return EXIT_FAILURE;
  }

  struct sockaddr_in serv_addr;
  memset(&serv_addr, 0, sizeof(serv_addr));
  serv_addr.sin_family = AF_INET;
  serv_addr.sin_port = htons(port);
  if (inet_pton(AF_INET, server_ip, &serv_addr.sin_addr) <= 0) {
    fprintf(stderr, "Địa chỉ IP server không hợp lệ: %s\n", server_ip);
    client_close_connection();
    return EXIT_FAILURE;
  }

  if (force_raw) {
    printf("Đang kết nối TLS 1.3 tới server %s:%d (Chế độ CLI thuần)...\n",
           server_ip, port);
  } else {
    printf("Đang kết nối TLS 1.3 tới server %s:%d...\n", server_ip, port);
  }

  if (connect(g_sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
    perror("Lỗi kết nối connect()");
    client_close_connection();
    return EXIT_FAILURE;
  }

  g_ssl = SSL_new(g_ssl_ctx);
  if (!g_ssl || SSL_set_fd(g_ssl, g_sockfd) != 1 ||
      !tls_configure_client_hostname(g_ssl, server_ip)) {
    tls_print_errors("Khởi tạo phiên TLS client thất bại");
    client_close_connection();
    return EXIT_FAILURE;
  }

  if (SSL_connect(g_ssl) != 1) {
    fprintf(stderr,
            "Bắt tay TLS 1.3 hoặc xác thực chứng chỉ server thất bại!\n");
    tls_print_errors("SSL_connect");
    client_close_connection();
    return EXIT_FAILURE;
  }

  const char *tls_ver = SSL_get_version(g_ssl);
  const char *tls_cipher = SSL_get_cipher_name(g_ssl);

  // Tự động bật TUI nếu chạy trên terminal thật (isatty), ngược lại rơi về CLI
  // thường
  if (!force_raw && isatty(STDIN_FILENO)) {
    ui_init(true);
    ui_add_message_fmt(
        "%sĐã kết nối an toàn tới %s:%d [%s / %s]!%s", COLOR_GREEN, server_ip,
        port, tls_ver ? tls_ver : "TLS", tls_cipher ? tls_cipher : "unknown",
        COLOR_RESET);
    show_help();
  } else {
    ui_init(false);
    printf("%sĐã kết nối an toàn tới server [%s / %s]!%s\n", COLOR_GREEN,
           tls_ver ? tls_ver : "TLS", tls_cipher ? tls_cipher : "unknown",
           COLOR_RESET);
    show_help();
    print_prompt();
  }

  char recv_buf[BUFFER_SIZE];
  int recv_len = 0;

  while (1) {
    fd_set read_fds;
    fd_set write_fds;
    FD_ZERO(&read_fds);
    FD_ZERO(&write_fds);
    FD_SET(STDIN_FILENO, &read_fds);
    FD_SET(g_sockfd, &read_fds);

    // Chỉ đưa g_sockfd vào write_fds khi đang có job gửi file.
    if (g_send_job.active) {
      FD_SET(g_sockfd, &write_fds);
    }

    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = g_send_job.active ? 10000 : 50000;

    int max_fd = (g_sockfd > STDIN_FILENO) ? g_sockfd : STDIN_FILENO;
    int activity = select(max_fd + 1, &read_fds,
                          g_send_job.active ? &write_fds : NULL, NULL, &tv);
    if (activity < 0) {
      if (errno == EINTR)
        continue;
      perror("select");
      break;
    }

    // 0. Tranh thủ gửi 1 chunk file khi socket sẵn sàng ghi
    if (g_send_job.active && FD_ISSET(g_sockfd, &write_fds)) {
      send_next_file_chunk();
    }

    // 1. Có dữ liệu từ server đẩy về -> đọc hết cả buffer nội bộ của OpenSSL
    // (SSL_pending) và tách từng dòng '\n' chống dính gói.
    if (FD_ISSET(g_sockfd, &read_fds)) {
      bool disconnected = false;
      do {
        int space = BUFFER_SIZE - 1 - recv_len;
        if (space <= 0) {
          recv_len = 0;
          space = BUFFER_SIZE - 1;
        }
        int bytes_read = SSL_read(g_ssl, recv_buf + recv_len, space);
        if (bytes_read <= 0) {
          int ssl_err = SSL_get_error(g_ssl, bytes_read);
          if (ssl_err == SSL_ERROR_WANT_READ ||
              ssl_err == SSL_ERROR_WANT_WRITE) {
            break;
          }
          disconnected = true;
          break;
        }

        recv_len += bytes_read;
        recv_buf[recv_len] = '\0';

        char *newline_pos;
        while ((newline_pos = memchr(recv_buf, '\n', recv_len)) != NULL) {
          size_t line_len = (size_t)(newline_pos - recv_buf);
          char line[BUFFER_SIZE];
          if (line_len >= sizeof(line))
            line_len = sizeof(line) - 1;
          memcpy(line, recv_buf, line_len);
          line[line_len] = '\0';

          if (line_len > 0 && line[line_len - 1] == '\r') {
            line[line_len - 1] = '\0';
          }

          int consumed = (int)line_len + 1;
          memmove(recv_buf, recv_buf + consumed, recv_len - consumed);
          recv_len -= consumed;
          recv_buf[recv_len] = '\0';

          handle_server_line(line);
        }
      } while (g_ssl != NULL && SSL_pending(g_ssl) > 0);

      if (disconnected) {
        if (g_tui_enabled) {
          ui_add_message_fmt(
              "%s[MẤT KẾT NỐI] Máy chủ đã ngắt kết nối hoặc dừng hoạt động.%s",
              COLOR_RED, COLOR_RESET);
        } else {
          printf("\n%s[MẤT KẾT NỐI] Máy chủ đã ngắt kết nối hoặc dừng hoạt "
                 "động.%s\n",
                 COLOR_RED, COLOR_RESET);
        }
        break;
      }

      if (!g_tui_enabled) {
        print_prompt();
      }
    }

    // 2. Có thao tác bàn phím: TUI đọc từng phím 1 (raw mode), còn CLI đọc
    // nguyên dòng bằng fgets
    if (FD_ISSET(STDIN_FILENO, &read_fds)) {
      if (g_tui_enabled) {
        ui_process_key();
      } else {
        char user_line[BUFFER_SIZE];
        if (fgets(user_line, sizeof(user_line), stdin) == NULL) {
          printf("\nĐang thoát...\n");
          send_to_server(CMD_QUIT);
          break;
        }
        user_line[strcspn(user_line, "\r\n")] = 0;
        handle_user_input(user_line);
        print_prompt();
      }
    }
  }

  // Luôn khôi phục lại trạng thái terminal gốc và giải phóng TLS trước khi
  // thoát
  ui_cleanup();
  client_close_connection();
  return EXIT_SUCCESS;
}
