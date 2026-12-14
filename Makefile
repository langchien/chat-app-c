# ============================================================
# Makefile – Chat Application v2.0 (Modular Build + TLS 1.3)
#
# Task 1.1: Multi-module build with strict warning flags.
# Targets: make all, make server, make client, make certs, make clean
# ============================================================

CC      = gcc
CFLAGS  = -Wall -Wextra -Werror -g -O2 -I include
LDFLAGS = -lpthread

# Source files
COMMON_SRC   = src/common/protocol.c src/common/crypto_utils.c src/common/tls_utils.c
SERVER_SRC   = src/server/main.c src/server/session.c src/server/router.c src/server/database.c src/server/file_transfer.c
CLIENT_SRC   = src/client/main.c src/client/net_handler.c src/client/ui_continuous.c

# Object files
COMMON_OBJ   = $(COMMON_SRC:.c=.o)
SERVER_OBJ   = $(SERVER_SRC:.c=.o)
CLIENT_OBJ   = $(CLIENT_SRC:.c=.o)

# Output binaries
SERVER_BIN   = server
CLIENT_BIN   = client

# Libraries
SERVER_LIBS  = -lpthread -lsqlite3 -lssl -lcrypto
CLIENT_LIBS  = -lpthread -lssl -lcrypto

# ---- Build targets ----

all: $(SERVER_BIN) $(CLIENT_BIN)

$(SERVER_BIN): $(COMMON_OBJ) $(SERVER_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(SERVER_LIBS)

$(CLIENT_BIN): $(COMMON_OBJ) $(CLIENT_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(CLIENT_LIBS)

certs:
	@chmod +x scripts/gen_certs.sh
	@./scripts/gen_certs.sh

# Compile .c -> .o
%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(SERVER_BIN) $(CLIENT_BIN)
	rm -f $(COMMON_OBJ) $(SERVER_OBJ) $(CLIENT_OBJ)
	rm -f *.o

.PHONY: all clean server client certs
