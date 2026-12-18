# Keep all default packaging artifacts inside the project's build directory.
ROOT := $(abspath ..)
VERSION := $(shell sed -n 's/^VERSION := //p' ../Makefile)
TOPDIR ?= $(ROOT)/build/rpm
ARCHIVE := $(TOPDIR)/SOURCES/euclid-$(VERSION).tar.gz
RPMBUILD ?= rpmbuild
RPMFLAGS ?=
SOURCE_DATE_EPOCH ?= $(shell git -C "$(ROOT)" log -1 --format=%ct 2>/dev/null || printf '0')
SOURCE_FILES := LICENSE README.md Makefile src tests emacs examples rpm \
                doc/MANUAL.md doc/IMPLEMENTATION.md doc/euclid.1

.PHONY: all rpm srpm source check FORCE clean
all: rpm

rpm: source
	$(RPMBUILD) -ba --define '_topdir $(TOPDIR)' --define '_tmppath $(TOPDIR)/tmp' $(RPMFLAGS) euclid.spec

srpm: source
	$(RPMBUILD) -bs --define '_topdir $(TOPDIR)' --define '_tmppath $(TOPDIR)/tmp' $(RPMFLAGS) euclid.spec

source: $(ARCHIVE)

# Include the current working tree, including intentional uncommitted sources.
# The historical report is excluded: it has no project GPL licensing grant.
$(ARCHIVE): FORCE
	mkdir -p "$(TOPDIR)/SOURCES" "$(TOPDIR)/BUILD" "$(TOPDIR)/BUILDROOT" "$(TOPDIR)/RPMS" "$(TOPDIR)/SRPMS" "$(TOPDIR)/tmp"
	tar -C "$(ROOT)" --sort=name --mtime="@$(SOURCE_DATE_EPOCH)" \
		--owner=0 --group=0 --numeric-owner --exclude='*.elc' \
		--exclude='__pycache__' --transform='s,^,euclid-$(VERSION)/,' \
		-czf "$@" $(SOURCE_FILES)

FORCE:

check:
	rpmspec -P euclid.spec > /dev/null

# A custom TOPDIR is left to its owner; clean only the normal project output.
clean:
	rm -rf "$(ROOT)/build/rpm"
