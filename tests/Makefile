# Accept both `make -C tests` and `make -f tests/Makefile`.
PROJECT_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
ifneq ($(CURDIR),$(PROJECT_ROOT))
.DEFAULT_GOAL := forward-tests
.PHONY: forward-tests $(MAKECMDGOALS)
forward-tests:
	+$(MAKE) -C "$(PROJECT_ROOT)" -f tests/Makefile $(if $(MAKECMDGOALS),$(MAKECMDGOALS),test)
ifneq ($(strip $(MAKECMDGOALS)),)
$(MAKECMDGOALS): forward-tests ;
endif
else
EUCLID_TEST_MAKEFILE := 1
ifndef EUCLID_BUILD_MAKEFILE
include Makefile
.DEFAULT_GOAL := test
endif

# Maintained suites. All test artifacts live below build/.
TEST_RUNNER := build/tests/runner
QUICK_UNITS := scalar_operations set_runtime semantic worklist
REGULAR_UNITS := $(QUICK_UNITS) frontend declarations ast program_ast names \
                 constants expression_types invariant_runtime pointer_addresses
RUNTIME_UNITS := collection_runtime collection_references record_runtime \
                 variant_runtime machine_runtime external_bindings \
                 native_components definition_runtime io_runtime
UNCHECKED_UNITS := collection_references external_bindings io_runtime
QUICK_BINARIES := $(addprefix build/tests/,$(QUICK_UNITS))
REGULAR_BINARIES := $(addprefix build/tests/,$(REGULAR_UNITS))
RUNTIME_BINARIES := $(addprefix build/tests/,$(RUNTIME_UNITS)) \
                    $(addprefix build/tests/,$(addsuffix -unchecked,$(UNCHECKED_UNITS)))
INTERNAL_BINARIES := build/result-interface-test build/module-contexts-test \
                     build/cgen-resources-test build/resource-limits-test \
                     build/import-listing-test
SANITIZE_FLAGS := -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
SANITIZE_RUNTIME_BINARIES := $(patsubst build/tests/%,build/tests/sanitize/%,$(RUNTIME_BINARIES))

.PHONY: check check-build test test-build test-stress test-sanitize test-list
.PHONY: clean-tests test-sanitize-runtime
check-build: $(TARGET) $(TEST_RUNNER) build/tests/probe $(QUICK_BINARIES)
test-build: check-build $(REGULAR_BINARIES) $(RUNTIME_BINARIES) $(INTERNAL_BINARIES)

check: check-build
	sh tests/harness/selftest.sh
	$(TEST_RUNNER) --tier quick

test: test-build
	sh tests/harness/selftest.sh
	$(TEST_RUNNER) --tier regular

test-stress: $(TARGET) $(TEST_RUNNER)
	$(TEST_RUNNER) --tier stress --timeout 300

test-list: $(TEST_RUNNER)
	$(TEST_RUNNER) --tier regular --list

test-sanitize: build/euclidc-acceptance-sanitize $(TEST_RUNNER) test-sanitize-runtime
	ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=1 \
		TEST_CC="$(CC)" CC="$(abspath tests/harness/sanitize-cc)" \
		$(TEST_RUNNER) --tier regular --compiler build/euclidc-acceptance-sanitize --sanitize

# Reuse the same cases and expected diagnostics with instrumented binaries.
test-sanitize-runtime: $(TARGET) $(TEST_RUNNER) $(SANITIZE_RUNTIME_BINARIES) build/tests/sanitize/runtime.tsv
	ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=1 \
		$(TEST_RUNNER) --manifest build/tests/sanitize/runtime.tsv --group runtime

build/tests/sanitize:
	mkdir -p $@

build/tests/sanitize/%: tests/%.c $(wildcard src/*.h) | build/tests/sanitize
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SANITIZE_FLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

build/tests/sanitize/%-unchecked: tests/%.c $(wildcard src/*.h) | build/tests/sanitize
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SANITIZE_FLAGS) -DEUC_CHECKS=0 $(LDFLAGS) -o $@ $< $(LDLIBS)

build/tests/sanitize/runtime.tsv: tests/cases/index.tsv | build/tests/sanitize
	awk -F '\t' 'BEGIN { OFS = FS } $$2 == "runtime" { sub(/^build\/tests\//, "build/tests/sanitize/", $$5); print }' $< > $@

build/tests:
	mkdir -p $@

build/tests/probe: tests/harness/probe.c | build/tests
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

$(TEST_RUNNER): tests/harness/runner.c | build/tests
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

build/tests/%: tests/%.c $(OBJECTS) $(wildcard src/*.h) | build/tests
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(OBJECTS) $(LDLIBS)

build/tests/%-unchecked: tests/%.c $(OBJECTS) $(wildcard src/*.h) | build/tests
	$(CC) $(CPPFLAGS) $(CFLAGS) -DEUC_CHECKS=0 $(LDFLAGS) -o $@ $< $(OBJECTS) $(LDLIBS)

# Internal C tests and temporary-file fault injection.
build/module-contexts-test: tests/module_contexts.c $(OBJECTS) src/cgen_modules.h src/cgen_module_frames.h src/cgen_internal.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/module_contexts.c $(OBJECTS) $(LDLIBS)

build/result-interface-test: tests/result_interface.c $(OBJECTS) src/cgen_routines.h src/cgen_internal.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/result_interface.c $(OBJECTS) $(LDLIBS)

build/cgen-resource-failures.o: src/cgen.c $(wildcard src/*.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dtmpfile=cgen_test_tmpfile -Dfclose=cgen_test_fclose -Dfflush=cgen_test_fflush -Dfseek=cgen_test_fseek -c $< -o $@

build/cgen-types-resource-failures.o: src/cgen_types.c $(wildcard src/*.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dtmpfile=cgen_test_tmpfile -Dfclose=cgen_test_fclose -c $< -o $@

build/cgen-routines-resource-failures.o: src/cgen_routines.c $(wildcard src/*.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dtmpfile=cgen_test_tmpfile -Dfclose=cgen_test_fclose -c $< -o $@

build/cgen-record-helpers-resource-failures.o: src/cgen_record_helpers.c $(wildcard src/*.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dtmpfile=cgen_test_tmpfile -Dfclose=cgen_test_fclose -c $< -o $@

build/cgen-resources-test: tests/cgen_resources.c build/cgen-resource-failures.o build/cgen-types-resource-failures.o build/cgen-routines-resource-failures.o build/cgen-record-helpers-resource-failures.o $(filter-out build/cgen.o build/cgen_types.o build/cgen_routines.o build/cgen_record_helpers.o,$(OBJECTS))
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/resource-limits-test: tests/resource_limits.c $(OBJECTS) src/record_model.h src/semantic.h src/cgen_bounds.h src/cgen_module_walk.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/resource_limits.c $(OBJECTS) $(LDLIBS)

build/euclidc-acceptance-sanitize: $(SOURCES) src/main.c build/version.h $(wildcard src/*.h) | build
	$(CC) $(CPPFLAGS) -Ibuild $(CFLAGS) -g -O1 -fsanitize=address,undefined \
		-fno-omit-frame-pointer $(LDFLAGS) $(SOURCES) src/main.c -o $@ $(LDLIBS)

build/import-listing-test: tests/import_listing.c $(OBJECTS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) tests/import_listing.c $(OBJECTS) -o $@ $(LDLIBS)

# Remove binaries from older checkouts as well as obsolete caches.
OLD_TEST_BINARIES := io-runtime-test io-runtime-unchecked-test scalar-operations-test external-bindings-test external-bindings-unchecked-test \
                     native-components-test collection-references-test collection-references-unchecked-test collection-runtime-test pointer-addresses-test \
                     set-runtime-test definition-runtime-test invariant-runtime-test machine-runtime-test frontend \
                     semantic declarations ast-test program-ast-test names \
                     includes-test constants-test expressions-test expressions-sanitize record-runtime-test \
                     variant-runtime-test worklist-test

clean-tests:
	rm -f $(addprefix tests/,$(OLD_TEST_BINARIES))
	rm -rf tests/__pycache__

endif
