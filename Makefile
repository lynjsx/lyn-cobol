# Lyn COBOL (.lyncb) — Real GnuCOBOL 3.2 + Pure C11 Native Build
COBC      ?= $(shell command -v cobc || echo /opt/homebrew/bin/cobc)
CC        ?= cc
SDK_INC   := $(shell xcrun --show-sdk-path 2>/dev/null)/usr/include
BREW_INC  := $(shell brew --prefix gnucobol 2>/dev/null)/include
BREW_LIB  := $(shell brew --prefix gnucobol 2>/dev/null)/lib
CFLAGS    := -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter -Isrc/c $(if $(wildcard $(SDK_INC)/sqlite3.h),-I$(SDK_INC),) $(if $(wildcard $(BREW_INC)/libcob.h),-I$(BREW_INC),)
COBCFLAGS := -free -fstatic-call -I cobol/copybooks
LDFLAGS   := -lsqlite3 -lm -lpthread
# gcc warns about every text that a long path could cut short; the code checks or accepts that
CFLAGS    += $(shell echo 'int x;' | $(CC) -Werror -Wno-format-truncation -xc -c -o /dev/null - 2>/dev/null && echo -Wno-format-truncation)

# make COVERAGE=1: every C file counts its lines (gcov); see make coverage
ifeq ($(COVERAGE),1)
CFLAGS    := $(filter-out -O2,$(CFLAGS)) -O0 --coverage -DLYN_COVERAGE
COV_LD    := --coverage
endif

C_SRCS    := $(wildcard src/c/*.c)
C_OBJS    := $(patsubst src/c/%.c,build/obj/%.o,$(C_SRCS)) build/obj/lyn_runtime_files.o
C_HDRS    := $(wildcard src/c/*.h)
RUNTIME   := $(sort $(shell find runtime/dist runtime/ui runtime/port runtime/kit runtime/make runtime/new -type f ! -name .DS_Store))
COB_LIBS  := cobol/lyn-core.cob cobol/lyn-finance.cob cobol/lyn-security.cob
COB_OBJS  := $(patsubst cobol/%.cob,build/obj/cob_%.o,$(COB_LIBS))

.PHONY: all clean test check-demos coverage

all: bin/lyncb

# The first build: what the machine needs is there, or one sentence says what isn't
build/obj:
	@{ command -v $(COBC) && echo '#include <sqlite3.h>' | $(CC) $(CFLAGS) -E -xc -; } >/dev/null 2>&1 || { echo "Lyn COBOL needs GnuCOBOL 3.1.2 or later, a C compiler and SQLite's header sqlite3.h. Ubuntu, Debian: sudo apt install gnucobol3 build-essential libsqlite3-dev; macOS: xcode-select --install and brew install gnucobol"; exit 1; }
	@mkdir -p build/obj bin

build/obj/%.o: src/c/%.c $(C_HDRS) | build/obj
	$(CC) $(CFLAGS) -c $< -o $@

# The browser runtime goes into the binary, so it is found from whatever folder the server is started in
build/embed: tools/embed.c | build/obj
	$(CC) -O2 -std=c11 -Wall -Wextra $< -o $@

build/obj/lyn_runtime_files.c: build/embed $(RUNTIME)
	./build/embed $(RUNTIME) > $@.tmp && mv $@.tmp $@

build/obj/lyn_runtime_files.o: build/obj/lyn_runtime_files.c src/c/lyn_runtime_files.h
	$(CC) $(CFLAGS) -c $< -o $@

build/obj/cob_%.o: cobol/%.cob cobol/copybooks/LYN-API.cpy | build/obj
	$(COBC) -c $(COBCFLAGS) $< -o $@

build/liblyncob.a: $(C_OBJS) $(COB_OBJS)
	ar rcs $@ $(C_OBJS) $(COB_OBJS)

COMMA     := ,
UNAME_S   := $(shell uname -s)
FORCE_LIB := $(if $(filter Darwin,$(UNAME_S)),-Wl$(COMMA)-force_load$(COMMA)build/liblyncob.a,-Wl$(COMMA)--whole-archive build/liblyncob.a -Wl$(COMMA)--no-whole-archive)

# An app's compiled programs call back into the program that loads them: on Linux it has to export its names
EXPORT    := $(if $(filter Darwin,$(UNAME_S)),,-rdynamic)

bin/lyncb: cobol/lyn-cli.cob build/liblyncob.a cobol/copybooks/LYN-API.cpy | build/obj
	$(COBC) -x $(COBCFLAGS) cobol/lyn-cli.cob -Q "$(FORCE_LIB)" $(if $(COV_LD),-Q $(COV_LD),) $(LDFLAGS) -o $@

build/lyn_test: tests/run_all.c build/liblyncob.a
	$(CC) $(CFLAGS) $(EXPORT) $< $(FORCE_LIB) -L$(BREW_LIB) -lcob $(LDFLAGS) $(COV_LD) -o $@

build/lyn_batteries_test: tests/run_batteries.c build/liblyncob.a
	$(CC) $(CFLAGS) $(EXPORT) $< $(FORCE_LIB) -L$(BREW_LIB) -lcob $(LDFLAGS) $(COV_LD) -o $@

build/lyn_devtools_test: tests/run_devtools.c build/liblyncob.a
	$(CC) $(CFLAGS) $(EXPORT) $< $(FORCE_LIB) -L$(BREW_LIB) -lcob $(LDFLAGS) $(COV_LD) -o $@

build/lyn_broken_test: tests/run_broken.c build/liblyncob.a
	$(CC) $(CFLAGS) $(EXPORT) $< $(FORCE_LIB) -L$(BREW_LIB) -lcob $(LDFLAGS) $(COV_LD) -o $@

# The C tests, then every tests/test_*.mjs (Node 22 or later; those with a page also need Chrome)
test: bin/lyncb build/lyn_test build/lyn_batteries_test build/lyn_devtools_test build/lyn_broken_test
	@bad=; for t in ./build/lyn_test ./build/lyn_batteries_test ./build/lyn_devtools_test ./build/lyn_broken_test $(wildcard tests/test_*.mjs); do \
		case $$t in *.mjs) node $$t;; *) $$t;; esac || bad="$$bad $$t"; done; \
	if [ -n "$$bad" ]; then echo "Failed:$$bad"; exit 1; fi

# Line coverage of the C library: a build that counts, every test, then the report (tools/coverage.mjs).
# Starts from nothing, so that no file is counted from an older build.
coverage:
	rm -rf build bin/lyncb
	$(MAKE) COVERAGE=1 bin/lyncb build/lyn_test build/lyn_batteries_test build/lyn_devtools_test build/lyn_broken_test
	-$(MAKE) COVERAGE=1 test
	node tools/coverage.mjs $(COVERAGE_ARGS)

check-demos: bin/lyncb
	./bin/lyncb check examples/site
	./bin/lyncb check examples/kanban
	./bin/lyncb check examples/roster
	./bin/lyncb check examples/coop

clean:
	rm -rf build bin/lyncb examples/*/.lyn-cache examples/*/data examples/*/storage examples/*/database/*.sqlite*
