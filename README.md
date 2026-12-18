# Euclid

Euclid is a compiler for the historical Euclid programming language. Written
in C, it translates Euclid into C and uses GCC or Clang to produce native
executables. It emphasizes explicit access rights, checked type and value
transfers, and readable generated code.

The compiler supports parameterized types, stateful modules with initial and
final actions, records and variants, dynamic arrays, sets, collections and
pointers. The built-in `IO` module provides text and binary files. The
optional `Real` extension adds IEEE-754 binary64 arithmetic and `RealMath`.
Its header-based runtime is included with the compiler and compiled into
generated programs; no separate Euclid shared library is required.

This is a documented modern implementation profile. Its machine interface
is deliberately limited; unrestricted historical conformance and a general
foreign-function interface are not claimed.

## Quick start

You need Make, a C17 compiler and a POSIX environment. The tested target is
64-bit Linux with GCC or Clang. Building and running the maintained tests
does not require Python.
The regular `make test` suite additionally needs `jq` for its independent
JSON report checks; the fast `make check` suite does not.

```sh
make -j4
build/euclidc examples/hello.euc -o build/hello
build/hello
build/euclidc --version
make check
```

A complete program looks like this:

```euclid
type Main = module
    imports (var IO)

    initially
        imports (var IO)
    begin
        IO.WriteLn('Hello, Euclid!')
    end start
end Main
```

See [examples/](examples/) for short programs and larger examples.
Use `--emit-c` to inspect the translation:

```sh
build/euclidc --emit-c -o build/hello.c examples/hello.euc
build/euclidc --check-syntax examples/hello.euc
build/euclidc --enable-real examples/real.euc -o build/real
```

Add `-v` to show compilation phases, or `-vv` for source details and the
external C compiler command. Progress is written to standard error.

## Installation and packages

```sh
make install PREFIX="$HOME/.local"
```

The installation build records the runtime-header location for the selected
prefix. The installed compiler still needs a C compiler to produce
executables. `DESTDIR` is supported for package staging. The default
system-wide prefix is `/usr/local`.

Build local binary and source RPMs with `make -C rpm`. The package's `%check`
phase runs the fast `make check` suite. See
[installation and RPMs](doc/MANUAL.md#installation-and-rpms) for details.

## Documentation

- [User manual](doc/MANUAL.md): language, compiler, built-in modules,
  extensions, deviations and limitations.
- [Manual page](doc/euclid.1): invocation, options, files, exit status and
  examples; installed as `man euclid` and `man euclidc`.
- [Implementation guide](doc/IMPLEMENTATION.md): architecture, type and
  ownership contracts, tests, development workflow and remaining work.
- The historical report as [Markdown](doc/Report_on_the_programming_language_EUCLID.md)
  and an [original PDF scan](doc/Report_on_the_programming_language_EUCLID.pdf).

The [Emacs mode](emacs/) provides highlighting, structural indentation,
navigation and compiler commands without additional Lisp packages.
See [the editor instructions](doc/MANUAL.md#emacs).

## Tests and development

```sh
make check                         # fast package checks
make test                          # regular regression suite
make test-stress                   # additional depth and stress cases
make test-sanitize CC=/usr/bin/clang
make test-sanitize-runtime CC=/usr/bin/clang  # direct runtime cases only
make -C emacs test
make clean
```

Test rules live in `tests/Makefile`. The fast suite is a subset of the regular
suite; both also check the C test runner itself. Earlier large Python suites
have been replaced by a smaller explicit selection. The implementation guide
records its scope and coverage gaps. `make clean` removes generated files
without discarding source changes.

## License

The compiler, runtime, tests, Emacs mode, examples and original project
documentation are licensed under **GPL-3.0-or-later**. See [LICENSE](LICENSE)
for the full terms. The software is provided without warranty.

The historical Euclid report, including its scan, OCR and transcription, is
excluded from this licensing grant. Rights to that work remain with its
original rights holders; including it here grants no new license. The report
is therefore excluded from the RPM source archives and binary packages.
