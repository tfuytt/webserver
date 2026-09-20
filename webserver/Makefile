CC = gcc
CFLAGS = -Wall -g -I./include
SRC_DIR = src
OBJ_DIR = obj
BIN_DIR = .

SRCS = $(SRC_DIR)/main.c $(SRC_DIR)/server.c $(SRC_DIR)/http.c $(SRC_DIR)/utils.c $(SRC_DIR)/db.c
OBJS = $(SRCS:$(SRC_DIR)/%.c=$(OBJ_DIR)/%.o)
TARGET = webserver

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ -lmysqlclient

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

clean:
	rm -rf $(OBJ_DIR) $(TARGET) *.log

.PHONY: all clean