CC = gcc
CFLAGS = -Wall -Wextra -g -O2 -D_GNU_SOURCE -pthread -I./include
SRC_DIR = src
OBJ_DIR = obj
LDLIBS = -lmysqlclient -pthread

SRCS = $(SRC_DIR)/main.c $(SRC_DIR)/server.c $(SRC_DIR)/http.c $(SRC_DIR)/utils.c $(SRC_DIR)/db.c $(SRC_DIR)/conn.c $(SRC_DIR)/json.c
OBJS = $(SRCS:$(SRC_DIR)/%.c=$(OBJ_DIR)/%.o)
TARGET = webserver
JSON_TEST = tests/json_test

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDLIBS)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

$(JSON_TEST): tests/json_test.c $(SRC_DIR)/json.c
	$(CC) $(CFLAGS) -o $@ $^

test: $(TARGET) $(JSON_TEST)
	python3 tests/p0_test.py
	python3 tests/p1_test.py
	./$(JSON_TEST)

clean:
	rm -rf $(OBJ_DIR) $(TARGET) $(JSON_TEST) *.log

.PHONY: all clean test
