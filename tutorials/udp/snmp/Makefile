REPO_ROOT ?= ../../..

PROG ?= example    # Program we are building
DELETE = rm -rf    # Command to remove files
OUT ?= -o $(PROG)  # Compiler argument for output file
SOURCES = main.c $(REPO_ROOT)/mongoose.c       # Source code files
CFLAGS = -I$(REPO_ROOT) -W -Wall -Wextra -I.   # Build options

# Mongoose build options. See https://mongoose.ws/docs/getting-started/build-environment/
CFLAGS_MONGOOSE += -DMG_IO_SIZE=8192 -DMG_ENABLE_LINES
CFLAGS_MONGOOSE += -DMG_ENABLE_SNMP_SET=1 -DMG_SNMP_COMMUNITY=\"public\"
CFLAGS_MONGOOSE += -DMG_SNMP_WRITE_COMMUNITY=\"public\"

ifeq ($(OS),Windows_NT)   # Windows settings. Assume MinGW compiler. To use VC: make CC=cl CFLAGS=/MD OUT=/Feprog.exe
  PROG ?= example.exe
  CC = gcc
  CFLAGS += -lws2_32
  DELETE = cmd /C del /Q /F /S
  OUT ?= -o $(PROG)
endif

all: $(PROG)
	$(RUN) ./$(PROG) $(ARGS)

$(PROG): $(SOURCES)
	$(CC) $(SOURCES) $(CFLAGS) $(CFLAGS_MONGOOSE) $(CFLAGS_EXTRA) $(OUT)

clean:
	$(DELETE) $(PROG) *.o *.obj *.exe *.dSYM
