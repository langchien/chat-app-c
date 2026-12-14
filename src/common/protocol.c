// Các hàm tiện ích xử lý chuỗi dùng chung cho cả server và client.
#include "../../include/protocol.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

// Copy chuỗi an toàn thay cho strncpy: luôn đảm bảo có ký tự kết thúc '\0' ở
// cuối và không bị lỗi nếu src là NULL.
void safe_copy(char *dst, const char *src, size_t dst_size) {
  if (!dst || dst_size == 0)
    return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  snprintf(dst, dst_size, "%s", src);
}

// Cắt khoảng trắng thừa ở đầu và cuối chuỗi ngay trên buffer gốc (in-place).
// Chú ý: con trỏ trả về có thể bị dịch lên vài byte nếu đầu chuỗi có khoảng
// trắng, nên tuyệt đối không đem con trỏ trả về này đi free() nếu str là vùng
// nhớ malloc.
char *trim_whitespace(char *str) {
  while (isspace((unsigned char)*str))
    str++;
  if (*str == 0)
    return str;
  char *end = str + strlen(str) - 1;
  while (end > str && isspace((unsigned char)*end))
    end--;
  end[1] = '\0';
  return str;
}
