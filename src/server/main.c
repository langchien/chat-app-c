// Điểm vào của Server: mở TCP socket, chạy vòng lặp đơn luồng select() phục vụ
// nhiều client, quét heartbeat định kỳ và dọn dẹp kết nối sạch sẽ khi nhận
// Ctrl+C (SIGINT/SIGTERM).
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

static void sigint_handler(int sig) {
  (void)sig;
  g_running = 0;
}

// Quét toàn bộ client đang kết nối để xử lý kết nối chết ngầm (half-open):
// - Im lặng quá HEARTBEAT_TIMEOUT_SEC (45s) -> đá kết nối, giải phóng slot.
// - Im lặng từ HEARTBEAT_INTERVAL_SEC (15s) trở lên -> bắn 1 gói PING thăm dò.
static void check_heartbeats(void) {
  time_t now = time(NULL);
  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (g_clients[i].sockfd <= 0)
      continue;

    double idle_sec = difftime(now, g_clients[i].last_active);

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
// socket và đóng SQLite, tránh để file DB bị dở dang hoặc client treo chờ dữ
// liệu.
static void graceful_shutdown(int listen_fd) {
  printf("\n[Server] Caught SIGINT – initiating graceful shutdown...\n");

  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (g_clients[i].sockfd > 0) {
      send_to_fd(g_clients[i].sockfd, "%s Server is shutting down. Goodbye!",
                 RESP_SERVER_SHUTDOWN);
      disconnect_client(i);
    }
  }

  close(listen_fd);
  db_close();
  printf("[Server] All connections closed. Server stopped.\n");
}

int main(int argc, char *argv[]) {
  int port = DEFAULT_PORT;
  if (argc >= 2) {
    port = atoi(argv[1]);
    if (port <= 0 || port > 65535) {
      fprintf(stderr, "Error: Invalid port number %s\n", argv[1]);
      return EXIT_FAILURE;
    }
  }

  // Bắt buộc bỏ qua SIGPIPE trên Linux: nếu client đóng socket ngang mà server
  // vẫn gọi send(), mặc định OS sẽ giết chết tiến trình server. Khi bỏ qua,
  // send() chỉ trả -1 (errno = EPIPE).
  signal(SIGPIPE, SIG_IGN);

  // Dùng sigaction thay cho signal() để hành vi nhất quán trên Linux và KHÔNG
  // đặt SA_RESTART, nhờ đó khi bấm Ctrl+C lúc đang chờ trong select(), select()
  // sẽ thoát ra ngay với EINTR.
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = sigint_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);

  init_sessions();
  init_file_transfers();

  if (db_init(DB_PATH) != 0) {
    fprintf(stderr, "[Server] Fatal: Could not initialize database %s\n",
            DB_PATH);
    return EXIT_FAILURE;
  }

  int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    perror("socket");
    return EXIT_FAILURE;
  }

  // Bật SO_REUSEADDR để khởi động lại server ngay lập tức không bị dính lỗi
  // EADDRINUSE do socket cũ vẫn đang nằm ở trạng thái TIME_WAIT.
  int opt = 1;
  if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
    perror("setsockopt");
    close(listen_fd);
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
    return EXIT_FAILURE;
  }

  if (listen(listen_fd, 10) < 0) {
    perror("listen");
    close(listen_fd);
    return EXIT_FAILURE;
  }

  printf("===================================================\n");
  printf("   CHAT APPLICATION SERVER v2.0 (POSIX C - select)\n");
  printf("   Port:                   %d\n", port);
  printf("   Max concurrent clients: %d\n", MAX_CLIENTS);
  printf("   Heartbeat interval:     %ds\n", HEARTBEAT_INTERVAL_SEC);
  printf("   Heartbeat timeout:      %ds\n", HEARTBEAT_TIMEOUT_SEC);
  printf("   Press Ctrl+C for graceful shutdown.\n");
  printf("===================================================\n");

  // Vòng lặp sự kiện chính (Event Loop)
  while (g_running) {
    // Phải dựng lại read_fds ở mỗi vòng vì select() sẽ ghi đè tập fd sau khi
    // trả về
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(listen_fd, &read_fds);
    int max_fd = listen_fd;

    for (int i = 0; i < MAX_CLIENTS; i++) {
      if (g_clients[i].sockfd > 0) {
        FD_SET(g_clients[i].sockfd, &read_fds);
        if (g_clients[i].sockfd > max_fd) {
          max_fd = g_clients[i].sockfd;
        }
      }
    }

    // Trên Linux, select() có thể sửa lại giá trị timeout nên luôn phải gán lại
    // trước khi gọi
    struct timeval timeout;
    timeout.tv_sec = SELECT_TIMEOUT_SEC;
    timeout.tv_usec = 0;

    int activity = select(max_fd + 1, &read_fds, NULL, NULL, &timeout);
    if (activity < 0) {
      if (errno == EINTR)
        continue; // Bị ngắt bởi tín hiệu (ví dụ Ctrl+C), quay lại kiểm tra
                  // g_running
      perror("select");
      break;
    }

    // Hết 5s không có gói tin nào -> tranh thủ quét heartbeat rồi chờ tiếp
    if (activity == 0) {
      check_heartbeats();
      continue;
    }

    // Quét heartbeat cả khi server đang bận (đề phòng mạng đông khiến select()
    // không bao giờ timeout)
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
          char msg[] = "ERROR Server is full\n";
          send(new_fd, msg, strlen(msg), 0);
          close(new_fd);
          printf(
              "[Server] Rejected incoming connection: MAX_CLIENTS reached\n");
        } else {
          g_clients[slot].sockfd = new_fd;
          g_clients[slot].addr = client_addr;
          g_clients[slot].is_auth = false;
          g_clients[slot].username[0] = '\0';
          g_clients[slot].active_partner[0] = '\0';
          g_clients[slot].recv_len = 0;
          g_clients[slot].last_active = time(NULL);
          g_clients[slot].ping_pending = false;
          printf("[Server] New connection fd=%d from %s:%d (slot %d)\n", new_fd,
                 inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port),
                 slot);
          send_to_fd(new_fd,
                     "%s Welcome to Chat Server! Please REGISTER or LOGIN.",
                     RESP_NOTICE);
        }
      }
    }

    // 2. Đọc dữ liệu từ các client đang có sẵn byte trong bộ đệm nhận của
    // kernel
    for (int i = 0; i < MAX_CLIENTS; i++) {
      if (g_clients[i].sockfd > 0 && FD_ISSET(g_clients[i].sockfd, &read_fds)) {
        ClientSession *session = &g_clients[i];
        int space_left = BUFFER_SIZE - 1 - session->recv_len;

        // Client gửi 1 dòng dài hơn 4KB mà không có '\n' -> xả bỏ buffer để
        // tránh tràn bộ nhớ
        if (space_left <= 0) {
          printf("[Server] Buffer overflow for fd=%d. Resetting buffer.\n",
                 session->sockfd);
          send_to_fd(session->sockfd, "%s Message too long", RESP_ERR);
          session->recv_len = 0;
          space_left = BUFFER_SIZE - 1;
        }

        ssize_t bytes_read =
            recv(session->sockfd, session->recv_buf + session->recv_len,
                 space_left, 0);
        if (bytes_read <= 0) {
          // bytes_read == 0: client chủ động đóng kết nối; < 0: lỗi socket ->
          // dọn sạch phiên
          disconnect_client(i);
        } else {
          session->last_active = time(NULL);
          session->ping_pending = false;

          session->recv_len += bytes_read;
          session->recv_buf[session->recv_len] = '\0';

          // Xử lý chống dính gói (sticky packet) và phân mảnh (fragmentation)
          // của TCP: Vòng lặp cắt từng dòng kết thúc bằng '\n' để xử lý, phần
          // byte dư chưa đủ dòng được dồn về đầu recv_buf bằng memmove() để
          // ghép tiếp ở lần recv() sau.
          char *newline_pos;
          while ((newline_pos = memchr(session->recv_buf, '\n',
                                       session->recv_len)) != NULL) {
            size_t line_len = (size_t)(newline_pos - session->recv_buf);
            char line[BUFFER_SIZE];
            if (line_len >= sizeof(line))
              line_len = sizeof(line) - 1;
            memcpy(line, session->recv_buf, line_len);
            line[line_len] = '\0';

            // Xóa '\r' nếu client chạy trên Windows / telnet gửi kiểu CRLF
            // ("\r\n")
            if (line_len > 0 && line[line_len - 1] == '\r') {
              line[line_len - 1] = '\0';
            }

            int consumed = (int)line_len + 1;
            memmove(session->recv_buf, session->recv_buf + consumed,
                    session->recv_len - consumed);
            session->recv_len -= consumed;
            session->recv_buf[session->recv_len] = '\0';

            handle_command(session, line);

            // Nếu lệnh vừa xử lý là QUIT và đã đóng socket thì dừng vòng while
            // ngay, tránh đụng vào session đã bị reset.
            if (session->sockfd == 0)
              break;
          }
        }
      }
    }
  }

  graceful_shutdown(listen_fd);
  return EXIT_SUCCESS;
}
