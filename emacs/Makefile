EMACS ?= emacs

.PHONY: all check test clean

all: check

check:
	$(EMACS) -Q --batch -L . --eval '(setq byte-compile-error-on-warn t)' \
		-f batch-byte-compile euclid-mode.el

test: check
	$(EMACS) -Q --batch -L . -l ../tests/euclid-mode-tests.el \
		-f ert-run-tests-batch-and-exit

clean:
	rm -f euclid-mode.elc
