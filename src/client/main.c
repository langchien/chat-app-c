// Điểm vào của Client: kết nối TCP tới server rồi chạy vòng lặp select() lắng
// nghe đồng thời cả bàn phím (STDIN_FILENO) lẫn socket mạng (g_sockfd) mà không
// cần tạo thêm thread phụ.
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
char g_username[MAX_NAME_LEN] = "";
char g_chat_partner[MAX_NAME_LEN] = "";
bool g_logged_in = false;

int main(int argc, char *argv[]) {
  char server_ip[64] = "127.0.0.1";
  int port = DEFAULT_PORT;
  bool force_raw = false;

  // Cho phép truyền cờ --raw / --simple-cli / --headless để tắt TUI (dùng cho
  // test tự động qua pipe)
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--raw") == 0 || strcmp(argv[i], "--simple-cli") == 0 ||
        strcmp(argv[i], "--headless") == 0) {
      force_raw = true;
    } else if (i == 1 && argv[i][0] != '-') {
      strncpy(server_ip, argv[1], sizeof(server_ip) - 1);
    } else if (i == 2 && argv[i][0] != '-') {
      port = atoi(argv[2]);
      if (port <= 0 || port > 65535) {
        fprintf(stderr, "Port không hợp lệ: %s\n", argv[2]);
        return EXIT_FAILURE;
      }
    }
  }

  // Tránh bị crash đột ngột nếu server tắt ngang lúc client đang gọi send()
  signal(SIGPIPE, SIG_IGN);

  g_sockfd = socket(AF_INET, SOCK_STREAM, 0);
  if (g_sockfd < 0) {
    perror("socket");
    return EXIT_FAILURE;
  }

  struct sockaddr_in serv_addr;
  memset(&serv_addr, 0, sizeof(serv_addr));
  serv_addr.sin_family = AF_INET;
  serv_addr.sin_port = htons(port);
  if (inet_pton(AF_INET, server_ip, &serv_addr.sin_addr) <= 0) {
    fprintf(stderr, "Địa chỉ IP server không hợp lệ: %s\n", server_ip);
    close(g_sockfd);
    return EXIT_FAILURE;
  }

  if (force_raw) {
    printf("Đang kết nối tới server %s:%d (Chế độ CLI thuần)...\n", server_ip,
           port);
  } else {
    printf("Đang kết nối tới server %s:%d...\n", server_ip, port);
  }

  if (connect(g_sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
    perror("Lỗi kết nối connect()");
    close(g_sockfd);
    return EXIT_FAILURE;
  }

  // Tự động bật TUI nếu chạy trên terminal thật (isatty), ngược lại rơi về CLI
  // thường
  if (!force_raw && isatty(STDIN_FILENO)) {
    ui_init(true);
    ui_add_message_fmt("%sĐã kết nối thành công tới server %s:%d!%s",
                       COLOR_GREEN, server_ip, port, COLOR_RESET);
    show_help();
  } else {
    ui_init(false);
    printf("%sĐã kết nối thành công tới server!%s\n", COLOR_GREEN, COLOR_RESET);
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
    // Nếu lúc nào cũng theo dõi write_fds thì select() sẽ trả về ngay lập tức
    // -> ăn 100% CPU.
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

    // 0. Tranh thủ gửi 1 chunk file khi socket sẵn sàng ghi -> vẫn gõ chat bình
    // thường trong lúc upload
    if (g_send_job.active && FD_ISSET(g_sockfd, &write_fds)) {
      send_next_file_chunk();
    }

    // 1. Có dữ liệu từ server đẩy về -> tách từng dòng '\n' giống hệt cơ chế
    // chống dính gói ở server
    if (FD_ISSET(g_sockfd, &read_fds)) {
      int space = BUFFER_SIZE - 1 - recv_len;
      if (space <= 0) {
        recv_len = 0;
        space = BUFFER_SIZE - 1;
      }
      ssize_t bytes_read = recv(g_sockfd, recv_buf + recv_len, space, 0);
      if (bytes_read <= 0) {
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

  // Luôn khôi phục lại trạng thái terminal gốc trước khi thoát
  ui_cleanup();
  close(g_sockfd);
  return EXIT_SUCCESS;
}
