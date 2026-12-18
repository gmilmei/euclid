# Euclid user manual

This manual describes `euclidc`, its supported language profile, and the
built-in library extensions. The [implementation guide](IMPLEMENTATION.md)
explains the compiler's architecture and development contracts. The
[manual page](euclid.1) is a shorter command-line reference.

The language reference is the *Report on the Programming Language Euclid*.
Both the [Markdown transcription](Report_on_the_programming_language_EUCLID.md)
and the [original PDF scan](Report_on_the_programming_language_EUCLID.pdf)
are retained in the repository. Consult the scan when the original typography
matters. Toronto Euclid does not define this compiler's feature set.

## Contents

1. [Installation and RPMs](#installation-and-rpms)
2. [Getting started](#getting-started)
3. [Compiler reference](#compiler-reference)
4. [Source text and names](#source-text-and-names)
5. [Values and simple types](#values-and-simple-types)
6. [Arrays, strings, records and variants](#arrays-strings-records-and-variants)
7. [Sets](#sets)
8. [Prototypes and type identity](#prototypes-and-type-identity)
9. [Modules, access rights and includes](#modules-access-rights-and-includes)
10. [Routines and control flow](#routines-and-control-flow)
11. [Bindings, pointers, collections and zones](#bindings-pointers-collections-and-zones)
12. [Checks and diagnostics](#checks-and-diagnostics)
13. [Built-in IO module](#built-in-io-module)
14. [Real and RealMath](#real-and-realmath)
15. [Machine interface](#machine-interface)
16. [Conformance and limitations](#conformance-and-limitations)
17. [Emacs](#emacs)

## Installation and RPMs

### Requirements and build

The compiler and test runner use C17 and POSIX process and file interfaces.
The tested native target is 64-bit Linux with GCC or Clang, eight-bit storage
units and 64-bit machine integers. Native machine-code routines have been
exercised on x86-64. This restriction is separate from the ordinary generated
C, which does not generally require machine-code extensions.

You need Make, a C compiler, its standard library and a linker. The optional
`Real` extension uses the C mathematics library. Emacs is needed only for
editor tests and byte compilation. Python is not a build or test dependency.
The regular `make test` suite requires `jq` for independent JSON validation;
building the compiler and running the fast `make check` suite do not.

```sh
make -j4
make check
make test
```

The compiler is `build/euclidc`. `make clean` removes generated build and test
files and the byte-compiled Emacs mode. It does not revert source changes.

### Installation

```sh
make install PREFIX="$HOME/.local"
```

The default prefix is `/usr/local`; use appropriate permissions when
installing there. Runtime headers are installed below
`PREFIX/share/euclid/runtime`. The installation build records that location.
Moving the compiler executable alone does not change its runtime-header
search path. Reinstall with the desired prefix instead.

`DESTDIR` stages an installation without changing the target prefix:

```sh
make install-build PREFIX=/usr
make install PREFIX=/usr DESTDIR="$PWD/build/stage"
```

Producing executables still requires a C compiler after installation.
`CC` selects **one executable**, not a shell command line. A wrapper script
can supply additional C compiler options. `--emit-c` itself does not need
the external compiler.

### RPM packages

```sh
make -C rpm
make -C rpm srpm
```

These rules create a local source archive and use `rpmbuild`. Install build
dependencies beforehand; the build does not download them. The SPEC follows
ordinary Fedora conventions for build flags, staging, license identifiers
and `%check`, without requiring a Fedora build service. An optional Emacs
subpackage contains the editor mode.

The historical report is not included in RPM source archives or binary
packages because its rights are separate from the project's GPL grant.
The project's own manuals and examples are included.

## Getting started

Save this as `hello.euc`:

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

Compile and run it:

```sh
euclidc hello.euc
./hello
```

A module type definition does not instantiate its variables. Program startup
creates an implicit instance of `Main`, runs its initial action and performs
its normal finalization on orderly exit. Other module type definitions do
not implicitly start additional programs.

The examples directory contains small programs and larger combinations of
language features:

| Program | Demonstrates |
| --- | --- |
| `examples/hello.euc` | Complete program and standard output |
| `examples/fibonacci.euc` | Pure function, counting loop and efficient Fibonacci |
| `examples/sets.euc` | Multiword sets and the sieve of Eratosthenes |
| `examples/records.euc` | Parameterized record, array field and independent snapshot |
| `examples/collections.euc` | A counted linked list and automatic acyclic release |
| `examples/files.euc` | Status-based binary I/O; creates `euclid-example.bin` |
| `examples/real.euc` | Explicit Real arithmetic and conversion; use `--enable-real` |
| `examples/modules/application.euc` | Independent instances of an included module |

For the module example, run from the repository root with
`euclidc -I examples/modules examples/modules/application.euc -o application`.
 Their source follows four-space structural indentation,
with imports nested below the associated routine or action header and
`begin` aligned with that header.

## Compiler reference

```sh
euclidc [OPTION]... SOURCE
```

| Option | Meaning |
| --- | --- |
| `-h`, `--help` | Display the short help and exit |
| `--version` | Print the compiler version and exit; no source file is required |
| `--check-syntax` | Check lexical and grammatical correctness of SOURCE only |
| `--emit-c` | Produce C source instead of an executable |
| `-o FILE` | Select the output filename |
| `-O` | Invoke the external C compiler with `-O2` instead of `-O0` |
| `-v` | Show compilation phases on standard error |
| `-vv` | Also show source files, semantic steps, settings and the C compiler command |
| `--main NAME` | Select another visible entry module type |
| `-I DIR`, `-IDIR` | Append an include directory; repeatable |
| `--no-checks` | Disable optional runtime language checks globally |
| `--enable-real` | Enable `Real`, real literals and `RealMath` |
| `--list-legality` | Write a partial report of observed scalar range checks |
| `--legality-format json` or `text` | Select the report format; JSON is the default |
| `--debug=MODE` | Select an internal diagnostic mode |
| `--help-debug` | Describe the diagnostic modes |
| `--` | Treat following arguments as filenames |

Without `-o`, C output replaces the source extension with `.c`; an executable
removes that extension. For an extensionless source name, executable output
adds `.out`. The driver refuses to overwrite the source file. It publishes
the output only after successful generation and removes its temporary files.
Compiler arguments are passed directly, without shell interpretation.

Progress is disabled by default. `-v` reports loading/parsing, semantic
checking, C generation, external compilation/linking and successful
completion. `-vv` adds source paths and byte counts, declaration/name/type
checking steps, entry and runtime settings, the external compiler's argument
vector and the final output path. Repeating `-v` selects the same detail as
`-vv`; the maximum level is two. Command arguments are quoted for display;
line breaks and tabs are escaped, and no displayed command is run by a shell.

Both levels work with syntax checking, internal diagnostic modes, C output
and legality reports. Only phases actually reached are reported, and a
failure does not produce a success message. All progress goes to standard
error, leaving token/AST listings and JSON on standard output unchanged.

```sh
euclidc -v hello.euc -o hello
euclidc -vv -O --enable-real examples/real.euc -o real
euclidc -v --check-syntax hello.euc
```

`--main` names a type, not an existing module variable. It accepts a
parameterless module type or an alias of an already bound prototype
application. An unbound entry prototype is rejected. The type must be visible
in the main source; selected includes and type aliases may provide it.

`--check-syntax` needs no entry type and does not load included sources.
It cannot be combined with `--main`, `-o`, `-O` or `--no-checks`.
`-O` controls C optimization only. It does not enable or disable language
checks. With `--emit-c`, the checking policy is already encoded in the C
output and needs no additional C compiler definition.

### Runtime library

The runtime is header based. Generated C includes the required files such
as `euclid_runtime.h`, `record_runtime.h` and `collection_runtime.h`; their
implementation is compiled into the resulting program. There is currently
no separate Euclid `.so` or `.a` to install or link. The runtime headers are
nevertheless required when generating executables and are included in normal
installation and RPM packages.

### Internal diagnostics

The modes are `tokens`, `declarations`, `names`, `imports`, `types`,
`expression-ast` and `ast`. They do not produce an executable and cannot be
combined with other frontend modes or output options. Their diagnostic
formats are internal and may change. `expression-ast` expects an expression
fragment rather than a complete source unit.

```sh
euclidc --debug=tokens hello.euc
euclidc --debug=ast hello.euc
euclidc --debug=imports hello.euc
euclidc --help-debug
```

There is no separate `euclidc-dev` executable. Intermediate semantic modes
may report deferred obligations in generic definitions. Such counters are
development observations, not a count of missing language features or a
substitute for checking concrete uses.

### Compiling generated C separately

```sh
euclidc --emit-c -o hello.c hello.euc
cc -std=c17 -O2 -I/usr/local/share/euclid/runtime hello.c -o hello
```

Use `-Isrc` when working in the source tree. Real programs additionally need
`-lm`. Ordinary output uses C17. Native machine-code bodies require the
documented GCC/Clang extensions. Generated internal C names and structures
are not a stable public C library ABI.

## Source text and names

### Identifiers, whitespace and comments

Identifiers start with an ASCII letter and may continue with letters,
digits or `_`. Uses are case-sensitive: `Main` and `main` are not
interchangeable. Declaration checking also applies the report's similarity
rules; differences involving break characters or spelling alone are not a
general way to evade name collisions.

Keywords are lowercase. Predefined names such as `SignedInt`, `Char`, `IO`
and `String` have their specified case. Whitespace and comments separate
tokens. LF starts a new source line; CR is whitespace, so CRLF is supported.

Comments extend from `{` to the first `}` and do not nest. Another `{`
inside a comment does not open a second level. Comment delimiters inside
literals are literal characters.

Grammar separator semicolons are optional at their defined unit boundaries,
even within a line. Commas and other required punctuation remain necessary.
A newline does not insert a token or implicitly repair a missing comma.

### Literals

| Kind | Example |
| --- | --- |
| Decimal integer | `42` |
| Octal integer | `52#8` |
| Hexadecimal integer | `2A#16` |
| Negative value | `-42`, a unary operator followed by a literal |
| Boolean | `true`, `false` |
| Character | `$A` |
| String | `'Hello'` |

Hexadecimal digits use `A` through `F`; a number starts with a decimal digit.
The source profile uses the ASCII spellings in the grammar rather than
additional historical Teletype or PL/I replacement symbols.

Strings use apostrophe delimiters. Dollar introduces an extension:
`$S` is a space, `$T` a tab, `$N` a newline, `$$` a dollar sign and `$'` an
apostrophe. Three digits after dollar form a numeric character extension.
A character literal is `$` followed by one extended character; for example,
`$$'` denotes an apostrophe.

Numeric character extensions require a machine-dependent module context,
including in unused and short-circuited expressions. They denote character
codes, not UTF-8 byte sequences. A three-digit value such as 999 is a valid
Unicode scalar in this profile.

Raw valid UTF-8 characters are accepted in literals. Raw tabs, LF and CRLF
inside literals are rejected; use `$T` and `$N`. A standalone CR remains
ordinary character value 13. Invalid UTF-8 in literals is diagnosed.
`Char` values are Unicode scalars. String lengths count characters, not
UTF-8 bytes, grapheme clusters or screen columns.

## Values and simple types

| Type | Current meaning |
| --- | --- |
| `Integer` | Mathematical integer type for constants, expressions and parameters; not a variable storage type |
| `SignedInt` | Storable integer from `-2^63` through `2^63-1` |
| `UnsignedInt` | Storable integer from `0` through `2^64-1` |
| `Boolean` | `false`, `true` |
| `Char` | Unicode scalars; surrogate values are invalid |
| `StorageUnit` | A storage unit with `sizeInBits = 8` |
| `AddressType` | Nonnegative native integer address representation |
| `Real` | Enabled only by `--enable-real` |

`Integer` does not provide arbitrary-precision arithmetic. Manifest and
stored integer values use native signed or unsigned words. The limits of
that representation are discussed under conformance and limitations.

An enumeration requires at least two values and defines their order.
A singleton subrange is still permitted. Subranges restrict a simple type:

```euclid
type Color = (red, green, blue)
type Small = -10 .. 10
```

Empty ranges are valid types but admit no assigned value. Runtime bounds
are supported for scalar variables, parameters and results. A subrange used
as an array or record component must satisfy the required manifestness
rules; this differs from a runtime-sized array index domain.

### Standard scalar operations and measures

`Abs`, `Odd` and `Chr` are predefined functions. Finite simple types provide
`first`, `last`, `Succ`, `Pred`, `Ord`, `Val`, `Min` and `Max` as applicable
to their domains. `Ord` returns an ordinal number; `Val` uses the selected
finite domain. For a finite type `T`, the call forms are `T.Succ(value)`,
`T.Pred(value)`, `T.Ord(value)`, `T.Val(integer)`, `T.Min(left, right)` and
`T.Max(left, right)`. Bounds are selected without arguments as `T.first`
and `T.last`. Successors, predecessors and conversions respect its bounds.
Character operations do not turn invalid representations into valid
characters through an unchecked numeric C cast.

Type measures `size`, `sizeInBits` and `alignment` describe the language's
specified representation. A module measure does not automatically include
all internal C frames, captures and checking data. It does not promise that
an arbitrary module instance can be reconstructed by copying those bytes.

### Constants, variables and manifestness

```euclid
const answer := 42
var count: SignedInt := answer
```

A constant can snapshot the current value of a variable. It is then fixed,
but is not manifest. Later changes to the source do not alter the snapshot.
Structured constants and value parameters have the required independent
value components.

The current compiler does not provide value equality for modules containing
owned collection state, including module fields nested in records. This is
a restriction of the compiler profile, not an additional Report rule for
all enclosing values.

Manifestness is a language classification, not an optimization. Literals,
enumeration values and suitable standard operations on manifest inputs may
be manifest. An ordinary user function call does not become manifest merely
because it is pure or has literal arguments. Algebraically eliminating its
contribution does not change that classification either.

A type definition cannot freely read mutable variable values or call
functions importing mutable state. Required immutable inputs must be bound
according to the language rules. These restrictions remain active with
runtime checks disabled.

An uninitialized variable has no promised initial value. Checked reads
diagnose missing initialization, including in components and function
results. An unchecked read does not mark the value initialized.

## Arrays, strings, records and variants

### Arrays and strings

```euclid
type Vector(length: Integer) = array 1 .. length of SignedInt
type Three = Vector(3)
var values: Three
```

Index domains are finite simple types. Arrays may have runtime bounds or no
elements. Nested arrays describe multidimensional structures. An element is
selected with `values(index)`. Bounds of an evaluated concrete type are not
recomputed from the original source expression on every access.

`IndexType` selects the index type; `ComponentType` selects the component
type. `value.ItsType` preserves a value's concrete type context. This applies
to saved array types with dependent components and to empty arrays: their
type information is not reconstructed from an arbitrary first element.

Assignments, value arguments, returns and comparisons enforce the necessary
bound and type compatibility. Assignment preserves the target's existing
bindings. Where source and destination overlap, required source values are
saved before destination writes begin.

`String(length)` is a packed array of Char indexed from `1` to `length`.
`StringIndex` runs from zero through `stringMaxLength = 2^63-1`. This is a
type bound, not a promise that a string of that size can be allocated.
An empty string is valid. A Char array is not a null-terminated C string.
The profile extends Report 6.2.1's StringIndex lower bound from one to zero
to support empty strings.

### Records and structured literals

```euclid
type Point = record
    var x: SignedInt := 0
    var y: SignedInt := 0
end Point
```

Records may contain constant fields, parameterized types, runtime-sized
array fields and nested values. Defaults run during the corresponding
value construction. Whole-value assignment differs from selecting a
particular component such as `p.x`.

Structured literals use the component order determined by their target
type. Component count, types and the active variant must agree. A
parenthesized singleton must be distinguished from other parenthesized
expressions where the grammar permits it. Literal classification must not
change the value's initialization or ownership semantics.

### Variants and discrimination

A typical variant declaration has this shape:

```euclid
type Payload(flag: Boolean) = record
    case flag default false of
        true =>
            var number: SignedInt := 0
        end true
        false =>
            var letter: Char := $?
        end false
    end case
end Payload
```


A record prototype can have a tag and a case part. A concrete tag selects
the active alternative. `any` denotes the designated mutable variant
family, not a universal value type. A default tag selects the initial arm
and its defaults; without a default the variant part can be uninitialized.
Common fields remain separate from that tag state.

A structured literal for an any-tag record requires a default tag. To
initialize without a default, use a named record value with a concrete variant.

The discriminating forms bind a value or a view before selecting arms.
The schematic forms are:

```text
case const selected := expression of
    label => ... end label
    otherwise => ...
end case

case var selected bound to variable of
    label => ... end label
    otherwise => ...
end case
```

A readonly binding can be used instead of a writable one. These are syntax
patterns; the labels and selected fields must match the actual variant.

Only the active arm is read, compared and managed as a value. Whole-value
assignment to an `any` variable may change its arm, transferring references
and handling the old and new components. Assignment in the other direction
to a fixed tag requires suitable discrimination. A fixed reference cannot
be presented as an unrestricted mutable `any` binding.

`bind` and discriminating `case` forms establish a suitable view of an
active alternative. The view borrows the original variable and has its own
validity conditions. Changing the variant does not leave every earlier
field view valid. Dynamic tag, type and binding conditions may require
runtime checks. The complete forms are specified in report sections 6.2.2,
7.4 and 9.2.

## Sets

```euclid
type Flags = set of 0 .. 130
const selected := Flags(0, 64, 130)
```

A set's base is a manifest finite simple type other than `StorageUnit`.
Unbounded `Integer` is not a finite base. There is no extra fixed limit of
16, 64 or 256 elements; the native bit and word counts must be representable
and sufficient memory must be available.

`S()` is empty; `S(all)` contains the entire base. Constructors accept
individual elements, intervals and simple types denoting subsets. Empty
intervals add no elements. Different base domains are not silently converted.
`BaseType` selects the underlying simple type.

| Operator | Meaning |
| --- | --- |
| `+` | Union |
| `-` | Difference |
| `*` | Intersection |
| `xor` | Symmetric difference |
| `=`, `not =` | Equality, inequality |
| `<=`, `>=` | Subset, superset |
| `in`, `not in` | Membership of a compatible simple value |

Strict ordering and integer `div`/`mod` are not set operations. Set
generators save their expression once and visit selected elements in
ascending order of the base type.

## Prototypes and type identity

A prototype describes a type with constant inputs. An application such as
`Vector(n)` binds its actual arguments once at its evaluation point. A named
concrete type declaration gets one binding per execution; variables using
that type reuse it. Re-executing a declaration may produce new bound values
and, for local opaque types, a new identity.

Returns, captures, `ItsType`, `ComponentType` and `ObjectType` carry the
saved type context and its owner. The original argument expression is not
a substitute for an already captured value. Copying a context does not
itself create another language-level pointer reference.

`unknown` and `parameter` are markers for their designated open prototype
and collection applications, not ordinary runtime values. `any` is valid
only for suitable variant tag inputs. An unbound prototype is not a
complete variable type.

Implicit `parameter` arguments are recovered from matching prototype inputs,
direct bounds or saved type descriptors. The compiler does not solve arbitrary
expressions backwards to infer a missing input. If inference fails, pass a
value whose type retains the matching prototype application.

Transparent structural types follow their structural and parameter
compatibility rules. Module definitions and exported opaque types retain
public identity. Equal native layouts do not imply equal types. Relevant
concrete extended parameters and the correct declaring environment matter;
not every syntactic reexport qualification introduces another identity.

Variables, local opaque types and exported type views therefore cannot be
merged solely because their spelling or C layout matches. Report sections
6.3 and 6.4 give the full compatibility rules.

## Modules, access rights and includes

### Definitions and instances

A source unit contains its optional include clause followed by type
declarations. Executable statements belong in routine or module-action
bodies. A module defines types, constants, routines and possibly instance data.
Only a module variable creates mutable instance state. Two variables of
the same module type are two instances. A qualified type name does not
create a hidden global library instance.

`imports` names the dependencies of a closed scope. Importing a constant
or type differs from accessing mutable instance data. `var` grants the
specified writable access; `readonly` grants borrowed read-only access.
Forwarding and reexporting must not strengthen those rights.

`exports` defines the public view, including available value operations.
Assignment and comparison of an opaque module value require the relevant
exports. This also applies to modules inside arrays, records and results.
A missing assignment operation cannot be bypassed with a raw C memory copy.

`pervasive`, explicit imports and permitted implicit dependencies follow
the report's scope rules. A mutable dependency required in an inner scope
does not disappear because an outer type or alias is visible. The `thus`
annotation can record resolved imports and implicit formals.
`--debug=imports` exposes this analysis for development, not as a stable
serialized interface.

### Actions and invariants

`initially` and `finally` use ordinary routine bodies with their own imports
and optional conditions. Module components are constructed in the specified
order and finalized in reverse lifetime order on normal exit. Early
`return` and `exit` use the same orderly cleanup paths. A fatal runtime
error does not promise execution of all final actions.

An `abstraction function` preceding a module invariant is a verification
annotation. Its syntax and source AST are retained, but its signature and
body are not semantically evaluated or emitted. Mathematical names inside
it do not create imports, captures or runtime bindings. It is not a callable
Euclid function and does not hide a real declaration of the same name.
The subsequent Boolean invariant remains executable.

Module invariants are checked at the relevant boundaries, including after
exported changes and when leaving exported operations. A method may
transiently violate its own invariant internally. Child modules and
forwarded field references retain required checks for their outer owners.

Abstraction functions and invariant checks are not a complete formal
verification system. The compiler does not provide a complete proof export.

### Includes and entry selection

```euclid
include Numbers from 'numbers.euc'
```

An include loads a source unit and selects definitions; it is not arbitrary
text insertion. Canonical paths share unit and symbol identity across
repeated loads and include cycles. Private dependencies of selected
definitions remain available. Loading a unit does not instantiate unrelated
sibling modules.

A relative include name is searched first against the compiler invocation's
working directory, then against each `-I` directory in argument order.
This rule applies at every nesting level. The including file's directory
is **not** added automatically. The entire written path is retained:

```sh
euclidc -I lib -I vendor/include examples/application.euc
```

An include of `src/numbers.euc` first searches `./src/numbers.euc`, then
`lib/src/numbers.euc`, then `vendor/include/src/numbers.euc`. Absolute names
are used directly. A syntax or read error in the first selected file is
not hidden by trying a later directory. The main source filename is not
searched in `-I`. Euclid include paths are not passed to the C compiler.

All required source units are translated together. Persisted module
interfaces and separate compilation have not been implemented.

## Routines and control flow

### Parameters and results

Procedures perform actions. Functions have a named result variable:

```euclid
function Twice(value: SignedInt) returns result: SignedInt =
begin
    return (value * 2)
end Twice
```

Functions must not have `var` or `readonly` parameters; those modes belong
to procedures. Value parameters are constant value bindings. `var` and
`readonly` borrow
particular variables with compatible access rights; they are not simply
alternative spellings of value copying. Nonassignable types remain distinct
from legal reference arguments. Runtime bounds, concrete module contexts
and nonmanifest record constants are compared at their required boundaries.

A function's result is constructed as a result variable and checked on
normal return. A saved result must not be retyped in the caller using
formal parameters whose activation has ended. `forward` connects a forward
declaration to its later completion. Preconditions and postconditions come
from the original signature; checking policy comes from the definition.

`inline` is a language annotation, not a promise of a particular C compiler
optimization. Recursion and closed import environments follow the ordinary
routine and scope rules.

### Expressions and operators

Integer arithmetic uses `+`, `-`, `*`, `div`, `mod` and unary minus.
With `Real`, `/` is real division. Comparisons include `=`, `not =`, `<`,
`<=`, `>` and `>=`. `in` and `not in` cover suitable type/range membership
and set membership. Boolean operations are `and`, `or`, `xor`, `not` and
`->`; the specified right operands are evaluated conditionally.
Parentheses make grouping explicit. From strongest to weakest, the main
levels are factor/application (including unary minus), multiplication and
`div`/`mod` (and Real `/`), addition/subtraction/`xor`, a relational operation,
Boolean `not`, `and`, `or`, then implication `->`. Thus `not x = y` negates
the relation. Parenthesize nested relations or implications rather than
assuming an unrestricted chain of comparison operators.

Native `mod` follows the sign of the dividend. Mixed signed/unsigned
multiplication or division uses an unsigned result domain only when the
required nonnegativity is established; otherwise the signed result range
applies. A generic `Integer` parameter does not gain the report's extended
operand guarantee simply because an actual value was transported unsigned.
Use a suitable unsigned or nonnegative subrange type for wide arithmetic.

Structured comparisons use the concrete type's value operations. With
checking enabled, finding an unequal early field does not bypass required
initialization checks on the complete operands.

### Statements and generators

Declarations precede statements within a block. Use a nested `begin ... end`
when a new declaration must capture a value after earlier statements.

Assignment uses `:=`. `begin ... end` introduces a block with local
declarations. `if ... then`, `elseif` and `else` select branches. `case`
accepts the permitted manifest labels and intervals, as well as the
specified structured and discriminating forms. Overlapping labels and
incorrect closing labels are diagnosed.

```euclid
for index in 1 .. 10 loop
    IO.WriteLn(index)
end loop
```

An index generator captures its bounds and traverses a finite index domain.
`decreasing` precedes `in`, as in `for index decreasing in 1 .. 10 loop`;
it reverses the specified direction. Endpoint handling does not
require an overflowing successor after the last iteration. A set generator
traverses a saved set value.

Use `for item in GeneratorType loop ... end loop` for a module generator.
A module generator exports `value`, `stop: Boolean` and a parameterless
`Next` procedure. One instance is created. Before each iteration, `stop`
is read; if true, the loop ends without reading `value`. Otherwise the
controlled constant gets a copy of `value`. `Next` is called after the body,
but not after an early exit or return. The generator instance follows normal
initialization and finalization rules.

`return(value) when condition` and guarded `exit` evaluate the Boolean
condition first. A false guard does not evaluate a return value or leave a
scope. This is control flow, not an optional assertion, so the guard remains
active with checks disabled.

`loop ... end loop` repeats a body. `exit` or `exit when condition` leaves
the appropriate loop. `return` leaves a routine; a function may return an
expression with `return(expression)`. Normal early exits run the required
local cleanup and postconditions. `assert`, `pre`, `post`, `checked` and
`not checked` are covered below.

## Bindings, pointers, collections and zones

### Borrowed bindings

A binding is declared at the declaration part of its block. Explicit forms
make its rights clear:

```text
bind var selected to values(index)
bind readonly source to packet.field
bind (var left to first, readonly right to second)
```

Do not infer write permission merely because a printed historical example
omits `var`. An omitted qualifier does not grant unrestricted writable access.


A binding designates existing storage and retains its originating access
rights and type context. It differs from an independent constant snapshot.
Bound elements, fields, module components and variant views must preserve
their concrete owners and lifetime. Whole-value assignment does not
arbitrarily rebind an existing destination.

Nonoverlap is checked **within** an import list and within an export list.
An imported variable may be reexported under a bound field name, provided
its rights are not strengthened. Statically known violations are compiler
errors; unknown overlap can require a runtime check.

### Collections and pointers

```euclid
var cells: counted collection of SignedInt
type Link = ^cells
var pointer: Link := cells.nil
```

Each execution of a collection declaration has a concrete identity.
Pointers into different collection instances are not interchangeable merely
because their payload layouts match. `nil` belongs to its collection;
`p^` designates an object. `C(p)` uses the specified collection access.
`ObjectType` preserves known concrete object inputs; only open inputs are
replaced by new actual arguments at allocation.

`New` allocates and normally constructs an object. Additional open type
and zone arguments follow its concrete signature. Standard-zone allocation
requires the appropriate writable `systemZone` import. Allocation and
release do not bypass the ordinary access rules.

| Form | Storage management |
| --- | --- |
| Ordinary `collection` | Explicit `Free`; leaving a scope does not free all its objects |
| `checkable collection` | Tracks references and permits checked release with exactly one reference |
| `counted collection` | Releases at zero owning references; has no `Free` operation |

`Free` sets the passed pointer to `C.nil`. In a checked scope, explicit
`Free` is allowed only for a checkable collection. Reference counting does
not automatically collect unreachable cycles.

`refCount` is available for the designated counted and checkable forms.
A reference-count maximum and an ownership transfer differ from merely
retaining a physical view of storage. An integer address owns no pointer
reference. A cached type description is not another language reference.

Variant changes, whole aggregate assignments and last-reference release
transfer contained references in the required order. Ordinary collection
state is not a freely copyable value; illegal copies are rejected even
inside nested aggregates. Legal reference and readonly arguments remain
separate cases.

### Zones

`systemZone` uses the host allocator. A user zone is a machine-dependent
module variable exporting `storageBlocks`, `Allocate` and `Deallocate`;
its storage-block objects contain `theStorage` as specified by the zone
contract. The zone instance and methods obey normal access rules.

Returned storage must have the required size, alignment, live owner and
valid block. A nil or misaligned allocation is not treated as a valid
Euclid object. The same type, value and reference machinery is used with
standard and user zones.

## Checks and diagnostics

### Default and local policy

Runtime language checks are enabled by default unless a condition is
already established statically. They include initialization, scalar ranges,
array bounds, concrete type compatibility, reference overlap, variant
bindings, assertions, routine conditions and module invariants.

`checked` and `not checked` control the enclosing definition's local policy.
The caller does not change the lexical policy of a routine. A forward
routine retains the original signature's conditions; its completed body
provides the local checking clause. Postconditions run at the common exit,
including early returns.

### Disabling optional checks

`--no-checks` disables optional language checks globally. Explicit conditions,
including their expressions, are not evaluated. Additional invariant
callbacks and captures needed only by those conditions are omitted.
Initial/final actions, ordinary value operations, and necessary type and
ownership contexts remain.

A manifest false type precondition is a static error even in an unchecked
scope. Ordinary type preconditions are checked at definition; prototype
conditions follow actual-argument binding. Reusing a bound named alias does
not run its conditions again. Open collection inputs are checked after
`New` supplies them and before constructing the object. Dynamic conditions
can be omitted by the applicable checking policy; actual arguments needed
by the type still evaluate normally.

Static errors, native allocation/address/layout limits, allocation failure,
I/O status handling and necessary representation operations are not
disabled. Explicit Real-to-integer conversions retain their range checks.

Unchecked native integer addition, subtraction, multiplication and negation
use word arithmetic. For other violations of disabled checks, neither a
diagnostic nor a particular result is promised. Correct programs retain
their behavior. Disabling checks does not make invalid types, expired
pointers or malformed input valid.

### Diagnostics and exit status

Diagnostics use `file:line:column: error: ...`, with additional `note:`
lines where appropriate. Positions are one-based. Columns count source
bytes, not displayed columns; a UTF-8 character or tab may occupy a
different visual width. Range diagnostics include values and bounds where
available; reference errors can point to the relevant declaration.
Driver file-operation errors also identify the affected temporary or final
output path and the operating-system error. External compiler startup and
execution errors identify the selected compiler. Paths are quoted using the
same display convention as verbose commands, so spaces, quotes and line
breaks remain distinguishable.

Selected static language errors append a reference such as
`[Report 7.3.1]`. It identifies the same numbered section in the historical
report's PDF and Markdown transcription, not a section of this user manual.
Currently reviewed mappings cover comment termination, invalid ASCII source
characters, Integer literal syntax, character/string syntax and escapes,
literal tab/newline spelling, declaration conflicts, explicit and
implicit importing, conflicting imports, module-import restrictions,
function restrictions and result assignability, non-callable abstraction functions,
enumeration cardinality, scalar standard-function arguments and selected
constant-domain failures, constant initializer types, array-component
manifestness, structured-constant grouping/counts, type-defined constant
component values and field/element/default subranges, initializer argument
and value type equality
including packing and record field initializers, missing prototype
arguments, their types/subrange domains, formal assignability and
`any`/`unknown`/`parameter` contexts, unknown actuals supplied to New,
declaration types and case-selector values, writable assignment
targets and compatible assignment values, known array rank/packing mismatches,
opaque type identity and manifest type arguments, module assignment/comparison
and value/reference parameter identities, exported value operations,
variable bindings/reference arguments, static scalar/array/module overlap and
collection-containment overlap,
duplicate variable imports, writable routine-import requirements,
calls through a module type that require an instance for imported module state,
import/export binding rights, exported signature dependencies and restrictions
on exporting module assignment/equality, module copy rights for components,
value parameters, constants and results, re-export and `with`-list visibility,
enumeration export ranges and their manifest bounds/local components,
and exported dereference/subscript rights,
the enclosing contexts, return types and Boolean guards required by escape statements,
Boolean `if`/`assert` conditions, case labels/end markers and discriminant
types, module/set generators, invalid index generators and constant
index-generator bounds, `ItsType` on a type rather than a value,
record variants, array declarations and String prototype/literal rules,
subrange bounds, set types/constructors,
StorageUnit/collection value operators, the machine-dependent context for
StorageUnit.address and numeric character escapes, forbidden export of machine-record variable fields,
fixed-address declaration contexts, manifest types/addresses, overlap,
alignment and duplicate instances, machine-dependent nested
declarations and code bodies, machine-record prototype restrictions,
alignment/field-position constants, Integer bit subranges and negative first
bits, nested field alignment, field widths/overlap and nonmanifest bit
bounds before the last variable field,
manifest Integer machine-code items, types containing collection state,
non-Real converter arguments, declarations, sizes and constant domains,
user routine arguments, known reference-type mismatches, no-result routines
used as values, operand types for arithmetic/logical/relational
operators, zero divisors in Integer constant expressions, forward
declarations, declaration order, pervasive declarations, closing names,
array indices, record/module fields, dereferencing and collection rules,
including Index/New/Free arity, zone module/exports/signature contracts,
`Free`, `refCount`, maximum reference counts and receiver requirements
for collection and StorageUnit components, collection size/alignment rejection
and missing defaults for literal initialization of any-tag records.
References are added only where the diagnosed rule has been checked against
the report; their absence does not mean a program is legal. Real-specific
errors and file/operating-system failures do not receive report references.

| Compiler status | Meaning |
| --- | --- |
| 0 | Success |
| 1 | Source, semantic or code-generation error; failed external C compilation |
| 2 | Invocation, file or driver infrastructure error |

A nonzero C compiler exit or signal is diagnosed as status 1. Failure to
create or wait for the child process is status 2. The generated executable
has its own execution and exit status. A diagnosed runtime language error
terminates it; a machine-code fault is not a normal language diagnostic.

## Built-in IO module

The historical language report does not define a standard I/O library.
`IO` is a documented extension using ordinary Euclid module, access-right
and lifetime rules. It does not introduce Pascal-style `value:width`
formatting syntax.

### Standard streams

`IO.Read`, `IO.ReadLn`, `IO.Write` and `IO.WriteLn` provide convenient
standard-stream operations. The existing variadic forms accept the supported
scalar arguments and Char arrays. Output prints values in sequence; include
spaces explicitly when wanted. `WriteLn` adds a line ending and flushes
standard output. These operations require the relevant `var IO` import.
Their diagnostic adapters terminate on an I/O failure.

Status-returning helpers include `IO.ReadLine(buffer, actual, status)`,
`IO.WriteText(buffer, count, status)`,
`IO.WriteField(value, width, status)` and `IO.Flush(status)`. They use the
same contracts as the corresponding file operations below. A status-returning
operation does not implicitly turn an error into a fatal diagnostic.

### File types and ownership

`IO.TextFile` and `IO.BinaryFile` are opaque module instance types. Each
instance owns its stream. They do not export assignment; neither a file
instance nor an enclosing aggregate may be copied by bypassing that
restriction. Use appropriate reference or readonly parameters instead.
Standard streams are borrowed and are never closed as owned file instances.

```euclid
var output: IO.TextFile
var status: IO.Status
output.OpenWrite('output.txt', status)
if status.kind = IO.Ok then
    output.Write('Hello', status)
end if
output.Close(status)
```

The type is made visible through `IO`; access to a concrete file follows
that instance's rights. A closed routine writing `output` imports
`var output`, rather than automatically requiring write access to all of
`IO`. Functions cannot perform file operations requiring mutable imports.

A final action closes an open owned stream on normal scope exit, including
normal early returns. Explicit `Close(status)` prevents a second close.
An implicit final close has no caller status parameter left; a close failure
therefore produces a diagnostic. Explicitly close a stream first when its
close errors must be handled by the program.

### Status values

`IO.Status` is an ordinary record with writable `kind: 0 .. 9` and
`hostError: SignedInt` fields. Ordinary assignment can save a status copy.

| Constant | Value | Meaning |
| --- | ---: | --- |
| `IO.Ok` | 0 | Success |
| `IO.EndOfFile` | 1 | No complete requested input value remains |
| `IO.InvalidData` | 2 | Malformed input or representation |
| `IO.RangeError` | 3 | Value, count or width outside its permitted range |
| `IO.NotOpen` | 4 | File is closed |
| `IO.WrongMode` | 5 | Operation is incompatible with the opening mode |
| `IO.AlreadyOpen` | 6 | Open requested on an already open instance |
| `IO.InvalidName` | 7 | Invalid filename, including an embedded null |
| `IO.NoMemory` | 8 | Allocation failure |
| `IO.HostError` | 9 | Host operation failed |

`hostError` is nonzero only for `HostError`. A successful operation resets
both fields to zero. A saved earlier status is not retroactively changed by
a later call. Scalar read failures leave their destination unchanged.
Block operations may report a successfully processed prefix.

### Common file operations

| Call | Contract |
| --- | --- |
| `OpenRead(name, status)` | Open an existing file for reading |
| `OpenWrite(name, status)` | Create or truncate a file for writing |
| `OpenAppend(name, status)` | Create or append for writing |
| `Close(status)` | Close the instance; already closed is successful |
| `Flush(status)` | Flush a writable stream's user-space buffer |
| `IsOpen` | Query whether the instance is open |
| `Eof(atEnd, status)` | Query a readable stream's end state |
| `TextFile.Eoln(atEnd, status)` | Query the text line-end state |

Filenames are Char arrays converted to UTF-8. Embedded nulls are invalid.
The host determines path syntax and valid names. Opening an already open
instance requires a preceding close. An empty name is passed to the host
and receives its opening status rather than an invented portable meaning.

A normal empty-file EOF query succeeds with `atEnd = true`. A failed
EOF/EOL query leaves its Boolean result unchanged. A value read at EOF
returns `EndOfFile`. Flushing does not promise durable storage on a device,
does not close a stream and is not an input-stream operation.

### Text files

Text operations take a status as their last argument:

| Call | Meaning |
| --- | --- |
| `Read(value, status)` | Read one supported integer, Boolean, Char, or enabled Real |
| `Write(value, status)` | Write one supported scalar or an entire Char array |
| `ReadLn(status)` | Consume the rest of the line including its ending |
| `WriteLn(status)` | Write an LF ending; unlike standard `IO.WriteLn`, does not add automatic flush |
| `ReadLine(buffer, actual, status)` | Read a bounded line into a Char array |
| `WriteText(buffer, count, status)` | Write the counted prefix of a Char array |
| `WriteField(value, width, status)` | Right-align a value in a field |

Integer and Boolean reads skip ASCII whitespace. Integers are decimal;
Booleans are `true` and `false`. A Char read consumes the next UTF-8
character, including whitespace. Malformed tokens or UTF-8 give
`InvalidData`; native or destination-domain overflow gives `RangeError`.
A failed scalar read preserves its destination. These API range and format
contracts remain active with optional language checks disabled.

`ReadLine` uses the whole capacity of a one-dimensional Char array,
independently of its lower index bound. `actual` counts stored Unicode
scalars. No null terminator or line ending is stored. CR, LF and CRLF each
count as one line ending. An empty line succeeds, even with a zero-capacity
buffer. EOF before data gives `EndOfFile` and zero characters; a final
unterminated line still succeeds with its characters.

If another character follows a full buffer on the same line, `ReadLine`
returns `RangeError` and leaves that next character unread. A following
call continues the same line. An ending directly after an exactly full
buffer is consumed. For decoding, host or range errors, the successful
prefix and its length remain available; the unused buffer remains unchanged.
An offending input character may already have been consumed.

`WriteText` does not read an unused suffix. Its count must be between zero
and the array capacity. `Write` writes the whole Char array.
`WriteField` counts Unicode scalars, not UTF-8 bytes or display columns;
negative widths produce `RangeError`. The value representation is the same
as `Write`.

### Binary files

`BinaryFile.Read` and `Write` support the designated concrete integer,
Boolean, Char and enabled Real values. `ReadByte` and `WriteByte` transfer
values in `0 .. 255`. Block operations are:

```euclid
input.ReadBytes(buffer, count, actual, status)
output.WriteBytes(buffer, count, status)
```

| Value | External format |
| --- | --- |
| Signed integer and subranges | 8 bytes, two's complement, little-endian |
| Unsigned integer and subranges | 8 bytes, little-endian |
| Boolean | 1 byte, only 0 and 1 |
| Char | 4 bytes, a Unicode scalar, little-endian |
| Byte operation | 1 byte, a value from 0 through 255 |
| Byte block | Exactly the counted bytes, without a header |
| Enabled Real | 8-byte IEEE-754 binary64, little-endian |

A byte operation is a logical value transfer, not a dump of a native
integer array's word layout. `AddressType` has no separate address codec.
`StorageUnit`, arbitrary enumerations, aggregate serialization and general
typed files are outside this external file format.

A scalar requires all of its bytes. A truncated value returns `EndOfFile`
and leaves the destination unchanged. Byte blocks use the first `count`
logical elements of a one-dimensional integer array. The count must fit the
array; even an empty block requires a correctly opened file.

A partial byte-block read reports the stored prefix length. A byte outside
the concrete destination element range gives `RangeError` without assigning
that element. Writes validate values in `0 .. 255`. Errors do not roll
back already written data or a successfully read prefix.

## Real and RealMath

Real arithmetic is an explicit extension enabled by `--enable-real`.
Without the option, real literals and the predefined `Real` and `RealMath`
names are not introduced. The option applies to includes, syntax checking
and internal diagnostic modes as well as executable output.

```sh
euclidc --enable-real -O examples/real.euc -o real-example
```

### Values and operators

The target must provide C `double` as IEEE-754 binary64. Supported literals
include `0.0`, `1.25`, `1e3`, `6.022e23` and `1.0E-6`. A decimal point
requires digits on both sides. An exponent requires digits after its
optional sign. `-2.75` is unary negation. `1` remains an integer, `1..4`
remains a range, and `1E2#16` remains a radix integer. Overflowing literals
are rejected; subnormal values and underflow follow native `double`.

Real operands must be of the same type; conversions to and from integers
are explicit. Operators are `+`, `-`, `*`, `/`, unary minus and comparisons.
`div` and `mod` remain integer-only. Real is storable in variables,
parameters, results and structured values, but is not ordinal: it is not
an array index, set base, subrange base or counting-loop domain.

NaN, infinities and signed zero follow native IEEE arithmetic. NaN is
unequal to itself; positive and negative zero compare equal, including
inside structured values. There are no additional arithmetic traps or
fast-math assumptions. `Real.size` is eight StorageUnits; alignment follows
the target's C `double`. No new machine-record or converter representation
is established by this extension.

### RealMath reference

All arguments and results below are Real unless indicated otherwise.
Names are case-sensitive. Ordinary runtime function calls do not become
manifest constants.

| Operation | Contract |
| --- | --- |
| `ToReal(value: Integer)` | Integer to binary64, with normal rounding |
| `ToSigned(value: Real)` | Truncate toward zero to SignedInt |
| `ToUnsigned(value: Real)` | Truncate toward zero to UnsignedInt |
| `Abs`, `Sqrt`, `Exp`, `Log`, `Log10` | One argument; `Log` is natural logarithm |
| `Sin`, `Cos`, `Tan`, `Asin`, `Acos`, `Atan` | One argument; angles in radians |
| `Atan2(left, right)` | C `atan2(y, x)`: left is y, right is x |
| `Pow(left, right)`, `Hypot(left, right)` | Two arguments |
| `Floor`, `Ceil`, `Round`, `Trunc` | Real results; Round sends half values away from zero |
| `IsNaN`, `IsFinite`, `IsInfinite` | One Real argument, Boolean result |

Constants are `Pi`, `E`, `NaN` and `Infinity`; negate Infinity for negative
infinity. Domain errors and overflow in the C mathematics library yield its
native NaN/infinity results. Explicit integer conversions instead reject
NaN, infinity and truncated values outside the destination range **before**
performing a C cast. This check remains mandatory under `--no-checks`.
`ToUnsigned(-0.5)` truncates to zero.

### Real input and output

Text output uses 17 significant digits and a decimal point (`%.17g`),
supporting binary64 round trips. Text input uses a whitespace-delimited
`strtod` token, including NaN and infinity. Invalid input gives
`IO.InvalidData`; overflowing finite input gives `IO.RangeError`.
Subnormal values and underflow follow native arithmetic. Failed reads leave
the destination unchanged. The runtime retains the initial C numeric locale.

Binary files preserve binary64 bit patterns, including negative zero.
There is no additional guarantee about NaN payloads. Incomplete input uses
the ordinary EOF contract without assigning the scalar destination.
Fixed-decimal and scientific-format selection are not additional APIs.

## Machine interface

### Frozen scope

The machine interface is intentionally frozen at its documented profile.
It supports specified representations and transfers of machine data; it
does not infer arbitrary Euclid object identity, ownership or lifetime
from foreign bytes. The following list describes supported groups, not
all possible cross-combinations:

- Native scalars, supported fixed arrays, records and machine records.
- Fixed addresses with supported layout and alignment.
- Explicitly supported converter pairs.
- Addresses of known live objects with available concrete type contexts.
- Native machine-code bodies and documented native routine entries.

Unknown foreign pointer targets, general reconstruction of external module
captures and bindings, arbitrary overlapping views, and automatic ownership
recovery are not supported. Pointer fields inside machine-record byte/bit
views remain outside the profile, including through aliases and arrays.
Existing additional supported cases do not imply a general guarantee.

An integer address owns no reference. Reverse conversion must establish
the storage region, concrete type, required inputs and owner from existing
information. Bytes alone do not provide them. Fixed-address storage and its
lifetime must be supplied by the host environment.

### Fixed addresses and machine records

A declaration such as `var word(at 1073741824): SignedInt` binds a variable
to that virtual byte address. The compiler does not map the address or free
its payload. Existing contents are readable without default initialization
rewriting them; an explicit initializer writes using normal assignment.
The address must be nonnegative and manifest. The required enclosing
module must be machine-dependent, and the applicable type must be manifest.

Machine records use explicit byte positions and optional bit intervals.
Bit zero is the least significant bit of the indicated byte; subsequent
bits continue into increasing byte addresses. Signed fields use two's
complement, with sign extension where required; unsigned fields use zero
extension. StorageUnit fields require eight bits. Pointer fields and
ordinary records without a specified standard representation cannot be
silently used as immediate machine-record fields.

`aligned mod a` requires a positive manifest power of two. Alignment may
exceed `max_align_t`. Record size and aligned array element stride differ;
size one and alignment 64 produce stride 64. The final variable field may
have runtime bit bounds where permitted; positions and alignment remain
manifest. Concrete widths, overlaps and native layout limits are checked.

The size is derived from the highest occupied bit: `at 0 bits 0 .. 7`
requires one byte. This deliberately resolves a printed report formula
that adds a byte at certain boundaries. The original text is preserved;
it was not an OCR error. An empty bit interval uses no bits and is allowed
only when the field itself requires no storage. Record size is not padded
to the next alignment boundary merely to describe its byte image.

### Explicit converters

Converters declare a representation conversion rather than an arbitrary
user-written conversion body. For example, a machine-dependent module can
provide the paired declarations for an appropriately sized machine record:

```euclid
type Words = machine dependent module
    exports (Hardware with (:=, =), ToWord, FromWord)

    type Hardware = machine dependent record
        var value(at 0): UnsignedInt
    end Hardware

    converter ToWord(Hardware) returns UnsignedInt
    converter FromWord(UnsignedInt) returns Hardware
end Words
```

Calls use the declared names, for example `Words.ToWord(value)`. The source
and target representations must be one of the supported pairs; matching
byte size alone does not prove arbitrary type, binding or ownership data.
Converters of `procedure` or `function` sources expose the documented native
entry representation, not a portable external callback interface. Conversion
of an address back to a pointer still requires a known live target and its
concrete context.

### Machine-code routines

Each manifest integer expression in a `code` body contributes one byte in
`0 .. 255`, in source order. There is no assembler syntax or portable
instruction set. The nearest enclosing module must be machine-dependent;
a normal inner module does not inherit that property automatically.

The generated ordinary routine wrapper still performs parameter/result
preparation, conditions, invariants and normal cleanup. A separate native
entry uses the actual generated C calling convention, including hidden
result, receiver, capture, type-context, initialization and ownership
arguments when required. Its generated signature is authoritative.

Native bytes are responsible for valid values, writes, references and
administrative channels. The compiler does not verify the instructions.
GCC/Clang `naked`, `noinline` and basic assembly `.byte` are used. Execution
has been validated on x86-64; other CPUs require different bytes and a
separate target assessment. This is not a general C FFI.

## Conformance and limitations

### Relationship to the report

The regular language is not intentionally reduced to a permanent Toronto-
style subset. Nevertheless, this implementation does not claim unrestricted
conformance to every historical requirement or a formal correctness proof.
The documented modern profile, representation bounds and incomplete proof
export must be considered explicitly.

| Area | Current contract or limitation |
| --- | --- |
| Character representation | ASCII identifiers; UTF-8 Unicode-scalar Char and strings |
| Special symbols | The grammar's ASCII spellings; no additional historical character-set aliases |
| Integers | Native signed/unsigned 64-bit representation; no arbitrary-precision Integer evaluator |
| Mixed integer arithmetic | Static carrier selection; the full union of negative and very large unsigned results is not one runtime tagged Integer type |
| Storage | Native size, alignment, address and allocation limits remain mandatory |
| Type measures | Language payload representation, not arbitrary internal C module frames |
| Machine records | Frozen supported representations; pointer fields in byte/bit views excluded |
| Machine code | Native CPU bytes and compiler-specific C entry convention; x86-64 execution assessed |
| Verifier output | `--list-legality` is partial, not a complete verifier or whole-program proof |
| Compilation model | All required source units translated together; no persisted separate-compilation interfaces |
| Foreign functions | No general C or multi-language FFI |
| Formatting | No standalone source formatter; Emacs supplies structural indentation |

Former fixed parser, AST, semantic traversal and expanded-module depth
budgets were removed using explicit work stacks and cycle handling. Old
reports mentioning the compiler's 256-level parser or 128-level expanded-
module limit describe earlier implementations, not current source limits.
There is still no promise of unbounded memory, generated C size or host C
compiler capacity.

Some runtime helpers for storage measures, external aggregate construction
and external binding-target search retain 128-level guards. These are
specific runtime/external representation limits, not a global source-parser
nesting rule. Ordinary logical type traversal must not be assumed to share
the same bound.

### Additional interpretations

Constants and structured value arguments use the documented snapshot
semantics; exported opaque and local declaration identities are retained.
Readonly sources are not made writable by an inferred copy, forwarding or
reexport. Optional checking policy changes diagnostics and check evaluation,
not static access rights, allocation ownership or necessary type data.

The machine-record size interpretation above, native arithmetic carrier
selection, program entry convention, native byte encoding and the IO/Real
extensions are implementation decisions. They are distinguished from
transcription corrections to the original report.

The source contains a typed legality model and a partial report. A complete
export of all legality assertions, control flow, activation semantics,
saved type contexts and runtime-helper checks remains deferred. No success
of `--list-legality` should be read as proving that all program obligations
have been discharged.

### What the tests establish

The maintained suite is a smaller explicit regression selection. Its fast
subset is suitable for packaging; regular, stress and sanitizer stages have
separate purposes. It does not reproduce every former generated cross-product
or every historical generated-C/ABI inspection. The implementation guide
records the retained cases and retired checks.

Historical phase D-671 closed seven documented work blocks with staged
coverage of 38,329 catalogue identities, using accepted historical evidence
as well as targeted fresh executions. It did not run the entire catalogue
again on every subsequent compiler revision. Its 100% figure is not the
coverage percentage of the current smaller suite or a proof of the language.
The unavailable original D-560 membership list remains an archival gap.

### Historical report copies

Both report formats are kept: Markdown for reading/search and PDF for
checking the original. The Markdown received a complete visual review of
all 90 physical PDF pages. Confirmed printed anomalies remain printed
anomalies; they are not silently converted into new language rules.
The report's rights are separate from the project's GPL grant.

## Emacs

`emacs/euclid-mode.el` is a standalone major mode for Emacs 27.1 or newer.
It needs no Tree-sitter grammar or extra Lisp package. Files use `.euc`.
Add the mode directory to your configuration:

```elisp
(add-to-list 'load-path "/path/to/euclid/emacs")
(require 'euclid-mode)
```

Opening an `.euc` file selects the mode automatically. Existing buffers can
use `M-x euclid-mode`. A packaged installation supplies its load-path setup.

| Key | Action |
| --- | --- |
| `TAB` | Indent the current line |
| `C-M-\\` | Indent a region |
| `C-M-i` | Complete keywords and predefined names |
| `M-;` | Standard comment handling |
| `C-c C-c` | Save and compile the current file |
| `C-u C-c C-c` | Compile with `-O` |
| `C-c C-k` | Save and run `--check-syntax` |
| `M-g n`, `M-g p` | Move through compiler diagnostics |

The mode supplies case-sensitive highlighting of declarations, matching
named `end` clauses, keywords, literals and predefined names. It also
provides Imenu navigation, structural four-space indentation and optional
electric indentation/pairing through the normal Emacs facilities.

Indentation follows structural tokens, independently of optional semicolons.
Routine/action imports are nested below their header; `begin` aligns with
the header, and the body is one level deeper. Comments, string contents and
character escapes must not introduce fictitious block tokens. The mode is
an editor aid, not a full semantic parser; incomplete expression
continuations can require manual adjustment.

```elisp
(setq euclid-indent-offset 4
      euclid-compiler "euclidc"
      euclid-compile-options '("--main" "Runner"))
```

The compiler can be an absolute path. Each option-list element is one
argument. Paths and individual arguments are shell-quoted by the compilation
command. Syntax checking deliberately omits compilation-only options such
as `--main`. Standard Emacs compilation navigation understands the compiler's
`file:line:column` diagnostics.
