VERSION := 1.0.0
EUCLID_BUILD_MAKEFILE := 1
CC := /usr/bin/gcc

CPPFLAGS := -Isrc
RUNTIME_DIR ?= $(abspath src)
CPPFLAGS += '-DEUCLID_RUNTIME_DIR="$(RUNTIME_DIR)"'
CFLAGS := -std=c17 -Wall -Wextra -Wpedantic -Werror
LDFLAGS :=
LDLIBS :=

TARGET := build/euclidc
SOURCES := $(filter-out src/main.c,$(wildcard src/*.c))
OBJECTS := $(patsubst src/%.c,build/%.o,$(SOURCES))

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
MANDIR ?= $(DATADIR)/man
DOCDIR ?= $(DATADIR)/doc/euclid
LICENSEDIR ?= $(DATADIR)/licenses/euclid
RUNTIME_HEADERS := euclid_runtime.h record_runtime.h collection_runtime.h \
                   external_bindings.h io_values.h set_runtime.h \
                   scalar_operations.h real_runtime.h io_runtime.h \
                   file_runtime.h machine_layout.h native_storage.h utf8.h

.PHONY: all clean install-build install install-emacs FORCE

all: $(TARGET)

$(TARGET): $(OBJECTS) build/main.o | build
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) build/main.o $(LDLIBS)

build/%.o: src/%.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c -o $@ $<

# Regenerate only when VERSION changes, including command-line overrides.
build/version.h: FORCE | build
	@printf '#define EUCLID_VERSION "%s"\n' '$(VERSION)' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp

build/main.o: src/main.c build/version.h | build
	$(CC) $(CPPFLAGS) -Ibuild $(CFLAGS) -MMD -MP -c -o $@ $<

-include $(OBJECTS:.o=.d) build/main.d

# Keep the development compiler usable in the tree. Only this driver object
# records the installed runtime path; DESTDIR must not become part of it.
install-build: build/euclidc-install

FORCE:

build/install-runtime-dir: FORCE | build
	@printf '%s\n' '$(DATADIR)/euclid/runtime' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp

build/driver-install.o: src/driver.c src/driver.h build/install-runtime-dir
	$(CC) $(CPPFLAGS) -UEUCLID_RUNTIME_DIR '-DEUCLID_RUNTIME_DIR="$(DATADIR)/euclid/runtime"' $(CFLAGS) -MMD -MP -c -o $@ $<

build/euclidc-install: $(filter-out build/driver.o,$(OBJECTS)) build/driver-install.o build/main.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

-include build/driver-install.d

install: install-build
	install -d "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(DATADIR)/euclid/runtime" \
		"$(DESTDIR)$(MANDIR)/man1" "$(DESTDIR)$(DOCDIR)/examples" "$(DESTDIR)$(LICENSEDIR)"
	install -m 755 build/euclidc-install "$(DESTDIR)$(BINDIR)/euclidc"
	install -m 644 $(addprefix src/,$(RUNTIME_HEADERS)) "$(DESTDIR)$(DATADIR)/euclid/runtime/"
	install -m 644 README.md doc/MANUAL.md doc/IMPLEMENTATION.md "$(DESTDIR)$(DOCDIR)/"
	install -m 644 examples/*.euc "$(DESTDIR)$(DOCDIR)/examples/"
	install -d "$(DESTDIR)$(DOCDIR)/examples/modules"
	install -m 644 examples/modules/*.euc "$(DESTDIR)$(DOCDIR)/examples/modules/"
	install -m 644 LICENSE "$(DESTDIR)$(LICENSEDIR)/"
	install -m 644 doc/euclid.1 "$(DESTDIR)$(MANDIR)/man1/"
	ln -sf euclid.1 "$(DESTDIR)$(MANDIR)/man1/euclidc.1"

emacs/euclid-mode.elc: emacs/euclid-mode.el
	+$(MAKE) -C emacs check

install-emacs: emacs/euclid-mode.elc
	install -d "$(DESTDIR)$(DATADIR)/emacs/site-lisp/euclid" "$(DESTDIR)$(DATADIR)/emacs/site-lisp/site-start.d"
	install -m 644 emacs/euclid-mode.el emacs/euclid-mode.elc "$(DESTDIR)$(DATADIR)/emacs/site-lisp/euclid/"
	install -m 644 emacs/euclid-init.el "$(DESTDIR)$(DATADIR)/emacs/site-lisp/site-start.d/"

build:
	mkdir -p $@

# Share one dependency graph, including when build and test goals are mixed.
ifndef EUCLID_TEST_MAKEFILE
include tests/Makefile
endif

clean: clean-tests
	rm -rf build
	+$(MAKE) -C emacs clean
