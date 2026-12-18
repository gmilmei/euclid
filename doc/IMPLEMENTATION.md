# Euclid implementation and development guide

This is the maintained engineering reference for the compiler. It consolidates
the earlier design notes, implementation reports, audits, review records and
project plan. The [user manual](MANUAL.md) defines the supported user-facing
profile; [euclid.1](euclid.1) describes invocation. The historical report is
retained separately in Markdown and PDF and is not silently rewritten to
match implementation choices.

The intended baseline is version 1.0 of the documented profile, not a claim
of unrestricted historical conformance. The machine interface remains
frozen. General FFI, persisted separate compilation and a complete verifier
export require new work rather than an interpretation of an old checklist
as authorization to implement them.

## Contents

1. [Repository and build](#repository-and-build)
2. [Compilation pipeline](#compilation-pipeline)
3. [Source, syntax and allocation ownership](#source-syntax-and-allocation-ownership)
4. [Names, rights and semantic convergence](#names-rights-and-semantic-convergence)
5. [Type views and definition environments](#type-views-and-definition-environments)
6. [Constants and native scalar arithmetic](#constants-and-native-scalar-arithmetic)
7. [Backend organization and emission](#backend-organization-and-emission)
8. [Values, layouts and descriptors](#values-layouts-and-descriptors)
9. [Routine interfaces and calls](#routine-interfaces-and-calls)
10. [Modules and stored contexts](#modules-and-stored-contexts)
11. [Collections, references and zones](#collections-references-and-zones)
12. [Variants, bindings and machine layouts](#variants-bindings-and-machine-layouts)
13. [Checking policy and legality export](#checking-policy-and-legality-export)
14. [Traversal and resource limits](#traversal-and-resource-limits)
15. [Tests and evidence](#tests-and-evidence)
16. [Installation and RPM maintenance](#installation-and-rpm-maintenance)
17. [Editor and examples](#editor-and-examples)
18. [Changing the compiler](#changing-the-compiler)
19. [Remaining work and decisions](#remaining-work-and-decisions)
20. [Documentation provenance and historical evidence](#documentation-provenance-and-historical-evidence)

## Repository and build

The project is implemented directly in C17. It does not require a parser
generator, a Python frontend, a generic VM or a separately installed AST
framework. Ordinary generated code is C17; machine-code entry bodies use
explicit GCC/Clang extensions.

| Location | Responsibility |
| --- | --- |
| `src/` | Compiler and runtime headers |
| `tests/Makefile` | Test builds, stages and cleanup of older artifacts |
| `tests/harness/` | C process runner, its probe and shell self-checks |
| `tests/cases/` | Declarative cases, exact expected data and migration provenance |
| `tests/*.c` | Direct API, runtime, fault-injection and integration tests |
| `tests/cgen/`, `tests/conformance/`, `tests/analysis/` | Retained source fixtures and diagnostic reproducers |
| `examples/` | Maintained user examples, including an include-based module example |
| `emacs/` | Standalone editor mode and packaged startup support |
| `rpm/` | Local source/binary RPM construction |
| `doc/` | The maintained manuals, manpage and original report copies |
| `build/` | All normal compiler/test/package artifacts |

The root Makefile owns compiler construction and installation and includes
the test rules from `tests/Makefile` in the same dependency graph. Mixed
parallel goals such as `make -j4 all check test-build` therefore build each
shared object or executable once. `make -f tests/Makefile check` uses the
same graph; `make -C tests` forwards all requested goals together in one
invocation from the project root. Clean operations should be separate from
build/test invocations.
Compiler sources are selected from `src/*.c`; `main.c` is excluded from the
reusable object list used by direct C tests. Dependency files use `-MMD -MP`.

Root `VERSION` generates `build/version.h`; `--version` uses that value and
needs no source operand. The content-compared header rebuilds `main.o` and
the sanitizer compiler when the version changes, including a command-line
override, without recompiling unchanged compiler objects.

Typical development commands are:

```sh
make -j4
make check
make test
make test-stress
make test-sanitize CC=/usr/bin/clang
make -C emacs test
make clean
```

The default development flags request C17 and strict warnings. Packaging
passes the distribution's optimization/hardening flags explicitly. The
compiler's own build flags are separate from flags it passes when compiling
a generated program. `CC` in the driver names one executable; a wrapper
can add generated-program flags.

### The runtime is a library of headers

The runtime has not been removed. It is primarily implemented by static
inline functions, structures and macros in headers. Generated C includes
these headers and compiles the needed implementation into the resulting
program. There is currently no separate `libeuclid.so` or `libeuclid.a`,
no dynamic runtime loader and no independent stable shared-library ABI.

| Header | Main role |
| --- | --- |
| `euclid_runtime.h` | Common values, initialization, scopes, checks and standard I/O adapters |
| `scalar_operations.h` | Defined native integer/domain operations |
| `utf8.h` | Unicode scalar encoding and decoding |
| `real_runtime.h` | Binary64 representation and checked explicit conversions |
| `io_runtime.h`, `file_runtime.h` | Shared stream/status/text/binary operations |
| `record_runtime.h` | Type graphs, described values, variants, copying and readiness |
| `collection_runtime.h` | Objects, zones, reference accounting and retirement |
| `external_bindings.h` | Proven external storage and binding descriptions |
| `io_values.h` | Language-level file/native component adapters |
| `set_runtime.h` | Word-based finite set operations |
| `machine_layout.h`, `native_storage.h` | Checked bit/byte extents, alignment and layout arithmetic |

These thirteen headers are the installed runtime closure. Compiler-private
headers such as `ast.h`, `semantic.h` and `cgen_internal.h` are not required
by a generated program and are not installed as a public development API.

## Compilation pipeline

The stages are deliberately distinguishable even though the ordinary driver
runs the necessary stages as one operation:

1. `source.c`, `lexer.c` and `token.c` retain source bytes, positions and tokens.
2. `parser.c` recognizes syntax and emits typed parse events through
   `parse_events.c`. Syntax-only checking can stop here.
3. `ast.c`, `ast_nodes.h` and `ast_children.c` build and traverse the AST.
4. `program.c` loads canonical source units and resolves selected includes.
5. `semantic.c`, `declarations.c` and `resolve.c` establish scopes, symbols,
   declarations, imports and references.
6. Type/member/binding passes prepare applications and concrete obligations;
   expression and constant analysis establish operation domains.
7. The C backend prepares reachable definitions, layouts, routine interfaces
   and value operations, then emits a complete staged C translation unit.
8. `driver.c` either publishes C output or invokes the external C compiler
   and publishes the executable after success.

`main.c` selects these paths. The current single executable exposes internal
stages only through `--debug=...`; the former development-only binary and
its preprocessor build mode are gone. Keep the normal driver and debug
paths on the same implementation rather than rebuilding a second frontend.

`-v` and `-vv` expose human-readable progress without selecting another
compilation path. `main.c` reports frontend boundaries and, at level two,
visits retained sources through `program_visit_sources`. `driver.c` reports
C generation, external compilation/linking and successful output publication.
The external command display and `execvp` use the same argument vector;
quoting is presentation only. All progress goes to stderr, and no completion
message is emitted after a failed stage. `tests/harness/verbosity.sh` checks
both levels, repeated flags, output isolation, includes and failure paths.

### Useful source entry points

| Question | Start here |
| --- | --- |
| Token spelling and lexical errors | `lexer.c`, `literal_values.c`, `utf8.h` |
| Grammar and parse-event ordering | `parser.c`, `parse_events.h` |
| AST lifetime and children | `ast.c`, `ast_nodes.h`, `ast_children.c` |
| Includes and source identity | `program.c`, `program.h`, `source.c` |
| Declaration scopes and symbols | `semantic.c`, `declarations.c`, `resolve.c` |
| Imports, effects and reference rights | `bindings.c`, `members.c`, `type_access.c` |
| Type applications and copied projections | `type_rules.c`, `array_projection.c`, `definition_rules.c` |
| Constants and scalar standards | `constants.c`, `constant_rules.c`, `literal_values.c`, `scalar_standard.c` |
| Record structure and compatibility | `record_model.c`, `expression_types.c` |
| Set semantics | `set_values.c`, `collection_types.c` for the related collection structure queries |
| Entry generation and common backend state | `cgen.c`, `cgen.h`, `cgen_internal.h` |
| External compiler and output publication | `driver.c` |
| Partial verifier infrastructure | `legality*.c`, `legality*.h`, `cgen_observer.c` |

## Source, syntax and allocation ownership

Source storage outlives token/AST references into it. Symbol names and other
retained identities must own or retain their backing storage where required;
releasing a temporary token buffer must not invalidate a symbol name.
Source positions describe byte offsets and one-based line/column locations.
A UTF-8 source column is not a screen column. Preserve those distinctions
when adding diagnostics or serializing retained source spans.

Driver filesystem diagnostics retain the failing operation's errno and
name the affected path; external process errors name the compiler. Source
read errors already identify their input through the diagnostic location.
Language-diagnostic section references use the original report's section
numbers, shared by its PDF and Markdown transcription. `diagnostic_emit_report`
appends `[Report SECTION]` to the same diagnostic line. Section numbers are
centralized in `diagnostics.c`; reviewed call sites select named enum values.
There is no automatic classification by diagnostic wording. The ordinary
`diagnostic_emit` path remains available for unmapped rules, notes and
implementation errors, with the same counting and null-stream behavior.
`REPORT_NONE` omits the suffix on shared reporting paths. The backend's
`cgen_error_report` uses the same map and preserves its first-error-only
failure handling; ordinary `cgen_error` selects `REPORT_NONE`.

The currently reviewed mappings are:

| Diagnosed rule | Report section |
| --- | --- |
| An unterminated comment or an unexpected nonzero ASCII source character outside the Real slash extension | 3.1 |
| Invalid Integer radix/suffix syntax, an unterminated string, invalid string/character escape syntax, or a literal tab/newline without its prescribed escape | 4 |
| Duplicate or known-similar declarations; imports conflicting with local declarations; duplicate explicit variable imports | 7.3.1 |
| A known identifier requires an explicit import; an import requests invalid binding rights | 7.3.3 |
| An implicitly imported identifier is used outside assertions | 7.3.2 |
| Imported state is used directly in a module definition; a module imports an incomplete routine; a user routine importing its module's variable state is called through the module type | 6.2.3.2 |
| A function declares reference parameters, imports a variable as `var`, or returns a type containing final actions that is not assignable | 11 |
| An enumerated type has fewer than two values; invalid scalar component receivers or argument lists/types; noncharacter `Succ`/`Pred`/`Val`/`Min`/`Max` constant-domain failures | 6.1.1 |
| Invalid argument lists/types for `Abs`, `Odd` or `Chr`; size/alignment or scalar standards requested on unbounded Integer; value operators on StorageUnit or an invalid receiver for its address component | 6.1.2 |
| Incompatible non-Real constant initializers or array-constant components; nonmanifest literal components; changed type-defined constant fields; record/array components or record field defaults outside declared subranges; invalid literal grouping or component counts; a user routine needs writable access to a readonly imported variable; invalid fixed-address context, nonmanifest component type, nonnegative manifest Integer address, overlapping variables or multiple instances of a type containing fixed-address storage | 7 |
| A user-defined prototype lacks actuals, receives too few/many actuals, a nonconstant/wrong-type actual or an actual outside its formal subrange; a prototype formal is not assignable; `any` does not correspond to a variant-only tag, or `unknown` occurs outside a collection object type | 6.3 |
| A binding or routine reference argument needs a variable/writable variable or matching known types; naming a packed or machine-record component; known binding overlap, collection-containment overlap among reference arguments/imports/exports, or use of a renamed variable | 7.4 |
| An assignment target is constant, readonly or otherwise not writable; incompatible non-Real assignment values | 9.1.1 |
| A return value lacks a function result or has an incompatible non-Real type; return outside a declared routine; exit without an enclosing loop | 9.1.3 |
| Invalid export binding rights, signature dependencies, re-exports, with lists or enumeration ranges; assignment export with a final action or assignment/equality export with imported variables; denied component access, dereferencing, subscripting or non-Real opaque value operations | 6.2.3.1 |
| A non-Real `if`/`elseif` condition is not Boolean | 9.2.2.1 |
| A non-Real executable `assert` expression is not Boolean | 9.1.4 |
| A case selector is a type rather than a value; case labels are nonmanifest, incompatible, overlapping, have an invalid end marker or fail to select one record variant | 9.2.2.2 |
| A set generator is a type rather than a value; invalid `decreasing`; missing or invalid `value`, `stop` or `Next` generator components | 9.2.3.2 |
| An ordinary record has an invalid closing name; a module definition appears in a record; known nonmanifest field subrange bounds; invalid variant tag/default/label manifestness, domains, coverage, overlap or end marker | 6.2.2 |
| An array index declaration is not a permitted simple type, its component declaration is not a type, or String arguments/literal shape/length violate the predefined packed Char-array definition | 6.2.1 |
| Non-Real subrange bounds are not ordered simple values of one type; bounds are not constant, or component bounds are not manifest | 6.1.3 |
| A non-Real set base is not a permitted simple type, or its type is not manifest | 6.2.5 |
| A set constructor element lies outside its base type, has an incompatible non-Real type, or names unbounded Integer instead of a finite base subrange | 8 |
| A user procedure receives the wrong number or incompatible types of arguments | 9.1.2 |
| A user function receives the wrong number or incompatible types of arguments; a known user routine without a declared result is used as a value | 8.2 |
| Invalid non-Real operands for multiplication, `div` or `mod`; a zero divisor in an Integer constant expression | 8.1.1 |
| Invalid non-Real operands for addition, subtraction, sign inversion or set `xor` | 8.1.2 |
| Incompatible comparisons, invalid ordered comparisons, membership and pointer/set/aggregate comparison restrictions | 8.1.3 |
| Invalid Boolean operands for `not`, `and`, `or` or implication | 8.1.4 |
| A declaration uses a non-Real value as its type; a known identifier/component is used before declaration; invalid/incomplete forward types; free variables or state-dependent function calls in type definitions; forbidden assignment/copying of types containing collection state; misaligned fixed-address variables or nested machine-record fields | 6 |
| A module has an invalid named or anonymous closing form | 6.2.3 |
| StorageUnit.address, a numeric character escape, a machine-code body, or a nested machine-dependent module/record is used outside a machine-dependent module | 6.2.3.3 |
| An abstraction function is called from Euclid code | 6.2.3.5 |
| A machine-record variable field is exported; a machine record defines a prototype; invalid non-Real alignment/field position or Integer bit subrange, a negative first bit, insufficient field width, overlapping fields or nonmanifest bit bounds before the last variable field | 6.2.4 |
| A variable is declared pervasive, or a pervasive declaration imports forbidden dependencies | 7.3 |
| Invalid routine forward headers/completions/import ordering, forbidden inline recursion/forward bodies, a mismatched routine closing name, `parameter` outside a routine formal type, or a nonmanifest/non-Integer non-Real machine-code item | 10 |
| A pointer declaration does not name a collection variable; forbidden collection storage/copying/initialization or value operators; collection components need a variable; invalid pointer arguments or Index/New/Free arity, missing/excess unknown actuals in New, counted/checked Free, refCount receivers, nonmanifest/non-UnsignedInt maximum reference counts or invalid zone modules/exports/signatures | 6.2.6 |
| An array access has the wrong number/type of indices, or a constant index is outside the declared bounds | 7.2.1 |
| A user record/module component is unknown, or a variable component is selected through the type rather than a value | 7.2.2 |
| A non-Real value/type is incorrectly dereferenced, or collection subscripting has an invalid pointer argument | 7.2.3 |
| Non-Real values have different opaque type identities or incompatible manifest prototype/exporting-module arguments; known user module identities/arguments differ in assignment, comparison, constants or routine parameters; incompatible record-field initializers, initializer function array arguments or named array literal components, including packing and field initializers | 6.4 |
| Non-Real converters have invalid arity, argument/source/target kinds, unequal sizes, out-of-domain constant values or an invalid enclosing module context | 6.5 |

Lowered routine arity checks reuse `semantic_call_report_section`: user
functions get 8.2, procedures get 9.1.2 and builtins retain no reference. The
no-result value guard gets 8.2 only for a known ordinary user declaration
that actually lacks a result. A declaration with a result but missing native
result storage retains no reference. Earlier initializer checks can still
diagnose the same source misuse under section 7; call ordering and discard
behavior remain intact. Array read/target/reference arity uses 7.2.1, and
resolved machine-record prototype aliases use 6.2.4. Explicit final actions
in function result components use 11, matching the frontend assignability
rule.

Scalar reference type mismatch gets 7.4 only when equality is known to be
`SCALAR_TYPES_DIFFERENT`, the called routine is user-defined and the shared
compatibility helper accepts the known non-Real types. A native unsigned-carrier
mismatch alone, unknown equality and builtin/Real/error/unknown cases retain
no reference. Regressions distinguish declared subrange mismatch from a
native-only unsigned mismatch, and retain valid dependent references to a
scalar and an array element. The native storage/lifecycle guards for missing
reference places and still-initializing variables remain unreferenced.

Other reviewed guards also retain no reference: missing defining contexts for
module results, unavailable inferred variant inputs, unprepared index/scalar
bounds and nonconverging native module-array binding metadata. The ordinary
routine body guard requires the `AST_ROUTINE_BODY` wrapper; it does not reject
valid machine code nested in that wrapper. A compile witness preserves native
procedure calls alongside the ordinary reference/result paths.

Backend module identity checks use 6.4 for known user types. Section 6.2.3
explicitly makes module declarations opaque, and 6.4 requires matching
extended parameters. `cgen_module_identity_report_section` normalizes
projection origins and excludes missing/non-type symbols and builtin module
identities. The same helper covers defining-type checks, assignment,
comparison and both routine parameter modes; known prototype argument
mismatches use it for reference/value parameters, assignment, constants and
comparison. Existing runtime argument comparisons and defining-type notes
remain unchanged. Regressions cover all five transfer modes, different
enclosing-module arguments, transparent aliases, nested module operations
and an exported method importing its module self reference. Direct and
aliased IO.TextFile/IO.BinaryFile mismatches retain no reference.

Missing module identities and absent native operand instances do not by
themselves establish a source type mismatch. Addressability fallbacks,
missing corresponding child instances, mismatched native template/origin
representations, missing containing/imported receiver contexts and receiver
path cycles therefore retain no reference. Source identity, argument and
export-permission rules remain separate. The equality checks for enclosing
module/record values containing collection state are implementation
restrictions: the general prohibition on direct collection operations does
not establish this exact transitive rule. They retain no reference, with
separate direct-module and wrapper-record negative controls.

Collection Index and New/Free arity guards use 6.2.6, preserving the existing
`allocation_type` exception for transformed allocation calls. Section 6.2.6
also explicitly defines a zone as a machine-dependent module variable with
exported `storageBlocks`, `Allocate` and `Deallocate`, including their pointer
binding modes and UnsignedInt parameters. The original short-circuit contract
checks remain intact. Section selection excludes Real/error/unknown critical
types, unresolved equality and unavailable pointer collection identity;
unrelated extra zone fields do not affect the decision. Regressions cover
missing exports, wrong scalar types, both pointer binding modes and Real
parameter/storage exclusions. The valid custom-zone witness checks ABI code
generation only; its callbacks are stubs. Existing collection runtime tests
retain ordinary allocation/free coverage.

The module converter's missing-receiver guard uses 6.5 only if its supported
module payload argument denotes a type instead of a value. A module value
without a recovered native receiver keeps the unreferenced context error.
Payload validation, checking order and first-error behavior remain intact.

Several related messages remain unreferenced internal guards: the zone
adapter cannot recover its validated native module receiver; an argument
recipe index/frame is missing or revisits an active recipe; and required or
provided closed object descriptors could not be prepared. These are native
recipe/descriptor states, not independently identified source rules.
Exporting, intermediate and defining module instances can likewise be absent
after receiver arguments were bound and saved contexts tried. Those generic
definition-chain failures retain no reference, as does `MODULE_ADDRESS_NONE`
in the native module-address emitter. The custom-zone witness also exercises
successful receiver/context preparation for its callback adapter.

Structured literal checks use section 7 for manifest scalar components,
type-defined constant component values, and declared field/element subranges.
`SCALAR_CONSTANT_NATIVE_LIMIT` remains unreferenced, and the record scalar
check also leaves `SCALAR_CONSTANT_UNKNOWN_RANGE` unreferenced as a missing
prepared-bound context. Real scalar fields and Real-array constant fields
retain the applicable exclusions. Matching aggregate constant components still
use the existing canonical payload comparison and runtime-constant bypass.

`semantic_constant_report_section` is the shared helper formerly named
`semantic_machine_constant_report_section`; it now serves both machine
constants and general literal components. Literal manifestness guards pass
the existing cached constant value instead of starting constant evaluation
just to choose a reference. Real/constant-error and unresolved/error types
therefore preserve their unreferenced paths and evaluation order.

Record/array initializer type mismatches use 6.4, whose expanded-definition
rules include initializer syntax, constant definitions and extended parameter
values. `cgen_array_type_report_section` shares the Real/error/unknown leaf
exclusions across field initializers and static/dynamic named-array literal
components. Singleton adaptation and the existing static/runtime layout
predicates stay intact. `runtime_literal_reject_report` changes only a
compilation diagnostic; conditional runtime rejection strings remain intact.

Parameterized-variant record literal manifestness gets section 7 only for
explicit structured or singleton literals. Typed record values retain no
reference if they reach this shared guard; normal record snapshots remain
accepted. Regressions cover a fixed function component and a valid manifest
literal across the parameterized variants.

Two lowering boundaries remain unreferenced: a missing concrete
`AST_RECORD_TYPE` identity is an internal prepared-context failure, and an
otherwise compatible array initializer without `constant.array_value` has no
static payload available for that lowering path. The latter is distinct from
a known non-array initializer, which can get 6.4. Supported runtime array
snapshots in constant record fields remain covered by the positive witness.

Initializer function array arguments also use 6.4 for known mismatches.
`cgen_type_compatibility_report_section` follows remaining array dimensions
with a `NodeChain`; Real/error/unknown leaves and cycles retain no reference.
The layout-based array helper delegates to it, sharing the policy with literal
and field checks. Known wrong scalar field initializer types use 6.4, while
unavailable constant payloads retain no reference. Field defaults outside a
declared subrange use 7, which makes initialization equivalent to assignment;
unknown ranges and native limits remain unreferenced. Regressions cover array
arguments, declared/default domains, native SignedInt limits and Real.

`component_bounds_report_section` uses only cached bound classification and
already evaluated values. A known nonmanifest record-field bound gets 6.2.2;
an array-component bound gets 6.1.3. Real, constant errors, missing
classification and unresolved/incomparable manifest values retain no
reference. Reference selection starts no new classification or evaluation.
An ordinary record's named absolute-address component uses 7, while a missing
component name remains an internal shape guard. Relative machine-record
offsets keep their existing path.

Several reviewed guards deliberately retain no reference: missing inferred
variant inputs; failures to refine, bind, instantiate or allocate concrete
alternatives; and recursive record/array native-layout preparation. Static
record-constant storage additionally requires manifest scalar type inputs,
an implementation constraint beyond the general constant prototype-argument
rule. Initializer parameter/capture adapters accept their supported value
ABI and immutable dependency forms; source function-parameter and
variable-import violations already have separate section 11/6 checks. The
backend adapter guards remain unreferenced. Ordinary native records still
cannot be nested as machine-record fields; converter support does not expand
that frozen profile.

The array-index fallback also remains unreferenced: valid fixed/implicit
runtime bounds were already accepted by the preceding dynamic-layout branch.
Its failure concerns unavailable/wrong-kind prepared bounds, not a blanket
language requirement for manifest array indices. Regressions retain valid
dynamic indices, constant function imports and static prototype inputs.
The separate finite-index predicate remains on its open review item.

Prototype value checks recover the original prototype from the formal's
declaring scope. `prototype_argument_report_section` reuses
`semantic_prototype_report_section`: user prototypes get 6.3, historical
String gets 6.2.1, and other builtins or missing contexts retain no reference.
The shared value checker preserves Real handling and notes; the manifest
formal-subrange check uses the same section selection. Regressions cover
ordinary and dependent formal bounds, wrong types, Real and successful
ObjectType applications. The last unreferenced `require_value` wrapper has
been removed; all its remaining callers now choose reviewed sections.

Section 6.3 also requires assignable constant prototype formals; section 11
requires assignable function results. Existing final-action containment
predicates remain intact. A declaration's known non-Real value used as a type
gets 6, and a type used as a case selector gets 9.2.2.2. New must receive an
actual for each unknown object-type parameter and no extras (6.2.6).

The unbounded Integer set-element rejection uses 8: a type element must be
the finite base or one of its subranges. This predicate tests mathematical
Integer, not a native word-size limit. The earlier provisional negative
`Points(Integer)` witness now expects section 8; finite subranges still work
and Real retains its unreferenced path.

Calling an abstraction function gets 6.2.3.5; its verification-annotation
note remains unreferenced. Conflicting imports get 7.3.1, consistent with
their declaration status under 7.3.3; existing exact/similar-name predicates
and same-origin include deduplication remain unchanged.

Manifest false type-precondition enforcement retains no reference. The Report
contains `preAssertion` syntax, and its Toronto appendix describes manifest
compile-time and checked runtime evaluation, but the compiler's enforcement
policy (including static rejection in unchecked scopes) is not assigned a
main-language section merely from that syntax. Scalar/module runtime strings
and checking guards remain unchanged. The dedicated IO.Eof/IO.Eoln type-use
error also stays unreferenced as a builtin input-state contract; independent
free/imported-variable errors retain their existing sections. Regressions
isolate those distinctions and include valid preconditioned allocation.

Machine-interface references describe existing restrictions without extending
the frozen profile. StorageUnit.address requires a machine-dependent enclosing
module (6.2.3.3), and machine-record variable fields cannot be exported
(6.2.4). Fixed-address overlap and repeated instances of a type containing
fixed-address storage use section 7; their explanatory notes remain
unreferenced. Regressions include valid nonoverlapping storage and permitted
machine-record type export, without accessing the fixed addresses at runtime.
The rejection of fixed-address records containing native module components
is a supported-layout boundary and retains no reference. Module components in
machine-record storage also remain an unreferenced profile boundary; converter
payload support does not imply machine-field support.

Section 6 defines `T.alignment` for every type. Fixed-address and nested
machine-record alignment failures therefore use section 6 regardless of
whether the required alignment is native, explicit or inherited. A zero
unavailable alignment and Real/error/unknown fixed-address leaf types retain
no reference. Regressions cover native scalar alignment, arrays of aligned
machine records, nested record alignment and the existing Real exclusion.

Section 7 also covers the required machine-dependent module-component context
and manifest type for fixed-address storage, and its nonnegative manifest
Integer address. The manifest-type walker keeps allocation/type errors
unreferenced on its secondary failure path, and the shared helper excludes
Real/error/unknown types and address values. Existing deep traversal tests
remain in place.

Machine-dependent nested module/record definitions and machine-code bodies
also require the machine-dependent enclosing context (6.2.3.3). Machine
records cannot define prototypes; their alignment must be a positive manifest
power of two, field positions must be nonnegative manifest Integers, and
fields must be wide enough and nonoverlapping (6.2.4). The backend width check
separates `MACHINE_SPAN_SMALL` from the native-domain failure; only the former
gets this reference. The overlap note remains unchanged and unreferenced.

`semantic_constant_report_section` excludes Real literals and Real-returning
calls, constant-evaluation errors and unresolved/error types from references
on shared alignment, field-position and code-item failures. Section 10
requires machine-code items to be manifest Integers, but their byte encoding
is implementation dependent. Accordingly, nonmanifest/non-Integer non-Real
items get section 10, while an otherwise valid manifest Integer outside
0..255 retains the unreferenced profile diagnostic. Regressions cover these
distinctions, successful aligned/disjoint record layout, native overflow and
the separate backend position limit. Backend position and alignment guards
now select the same sections for language-rule failures, while an otherwise
valid position or power-of-two alignment above `PTRDIFF_MAX` retains no
reference. The original predicates, checking order and first-error behavior
are preserved.

Both semantic and backend checks use 6.2.4 when a nonmanifest bit bound occurs
before the last variable field. They inspect the offending bound through the
shared helper, preserving the exclusions for Real, constant-evaluation errors
and unresolved/error types. Regressions cover lower and upper bounds, a native
overflow, and a valid dynamic final field followed by a constant component.
The missing-`at` guards in both passes remain unreferenced internal shape
checks: `parse_machine_field` always calls `parse_address`, which requires
`(at ...)`, and rejects the malformed source before these passes. Their
baseline work items are excluded rather than counted as newly mapped rules.

The `bits` type must be an Integer subrange (6.2.4). A known non-Real wrong
kind gets that reference, while an Integer type missing its range is an
internal shape failure. Non-Integer bound values use the shared Real/error
exclusion. `MACHINE_SPAN_BOUNDS` gets 6.2.4 only for a negative first bit;
oversized nonnegative first/last bits remain native-limit failures. The
original span calculation and empty-interval behavior remain intact.

Comment termination uses 3.1, as does unexpected nonzero ASCII punctuation
outside the Real slash extension. Missing character payloads and invalid
dollar escapes use 4; malformed UTF-8 remains unreferenced. The character
scanner records the failure category before escape scanning advances the
cursor. Numeric character escapes require a machine-dependent module
(6.2.3.3), including in short-circuited expressions. Regressions preserve
source spans and error counts and cover valid Unicode/numeric literals.
The generic AST-builder error wrapper remains unreferenced: its callers
report allocation or parser-event/operator inconsistencies after parsing.

Backend module-value permission failures use 6.2.3.1 for assignment, equality,
constant snapshots, value arguments and results, including nested module
components and module-array leaves. `cgen_module_export_report_section` shares
the missing-syntax/predefined-identity exclusion and is also used by the
backend IndexType check. The existing visibility predicates and checking
order remain intact. Regressions cover declaration-time and call-site value
parameters, discarded module results, nested constants, module arrays and
records, plus successful explicitly exported assignment/equality.

The record-component operation check also rejects copying values with owned
final actions when assignment is visible. It attaches 6.2.3.1 only if visibility
actually fails; the independent finalization branch retains no reference and
its existing message. A negative regression isolates that branch. The review
therefore keeps the export-permission mapping conditional and leaves the
native recursive finalization restriction unreferenced.

Export component checks use 6.2.3.1 for hidden re-exports, unknown members in a
`with` list, nested/top-level `with` lists on a value, and missing pointer `^`
or array `IndexType` rights. `predefined_view` factors the existing nominal
identity/scope exclusion used by field diagnostics; `export_report_section`
reuses it for type views without evaluating an unapplied prototype merely to
classify an error. Built-in module/RealMath aliases retain their unreferenced
paths. The backend IndexType permission check uses the same section for user
types and leaves predefined nominal identities unreferenced. Regressions cover
both direct array values and function-produced arrays, plus a positive
IndexType export and a negative RealMath re-export.

Enumeration export ranges use 6.2.3.1 for an invalid enclosing type,
non-manifest bounds, bounds from another enumeration and values outside the
exporting module's local components. The structural guard against a `with`
list on a range uses the same section; the parser currently rejects that form
before expansion. Real bounds and predefined type views remain unreferenced.
A missing enumeration ordinal is an internal context failure and retains no
reference. The generic expansion failure also retains no reference: it can
follow a local-component error or an allocation failure and adds no independent
language rule. Regressions cover the reachable language failures, a successful
range export, and the Real/native-overflow and secondary-error exclusions.

Collection component validation uses 6.2.6 for `Free` on counted collections,
`refCount` outside counted/checkable collections or on a pointer cell/partial
object, and collection operations selected through a type instead of a variable.
The optional maximum reference count must be a manifest UnsignedInt. Its
diagnostic remains unreferenced after constant-evaluation errors, for unknown
classification and for Real inputs; native overflow does not acquire a
secondary language-rule reference. Integer size/alignment and invalid
StorageUnit address receivers use 6.1.2. `value_component_report_section`
preserves the exclusions for Real, unknown/error types and built-in module
receivers, including aliases, while handling ordinary scalar/aggregate misuse.
Collection size/alignment rejection uses 6.2.6: a collection is explicitly a
variable, not a type, so section 6's general T.size/T.alignment rule does not
provide these members. Type receivers have already been rejected by the
separate collection-variable receiver check. Both component names have
reference witnesses.

The predefined String prototype uses 6.2.1, which declares its single length
parameter and its packed, one-dimensional `1 .. length` Char-array shape.
Missing/excess actuals, non-Real non-Integer lengths, record-field String
initializer shape errors and static literal shape/length mismatches use that
section. Projection, constant evaluation and bound expansion retain the same
reference. `semantic_prototype_report_section` recognizes historical String
as an explicit exception to its usual exclusion of built-in prototypes.
Real arguments and Real-array literal targets remain unreferenced. Runtime
literal rejection adds a section only on its compile-time branch; emitted
runtime checks retain their current strings. General array compatibility
failures still belong to their separate work items.

The entire `0 .. 9223372036854775807` String-length range diagnostic remains
unreferenced: the current StringIndex extends the Report's lower bound from
one to zero and uses a native-carrier ceiling. Empty strings remain valid.
Positive `String(0)` and negative profile-range/Real regressions protect this
boundary without changing the historical report.

Converter references use `semantic_converter_report_section`, shared by the
semantic and backend checks. It selects 6.5 unless the converter source or
target is Real; ordinary value checking also excludes Real arguments. This
covers the single argument, source/target type declarations, procedure/function
identifier sources, equal storage sizes and the required machine-dependent
enclosing module for implementation-dependent representations. Both early
module-payload and later scalar/aggregate size mismatch paths use one reporting
helper, with separate regression witnesses. Constant conversion source/target
domain errors use 6.5 with the same Real exclusion. Supported payload shapes,
native Integer representation and signed/unsigned carrier limits remain
implementation diagnostics. Missing prepared contexts or frozen parameters
are backend guards. Aggregate/module argument-view lookup failures retain
implementation diagnostics; a missing native view alone does not identify
a source kind/type violation. None
of these annotations expands converter behavior or the frozen machine interface.

Control-flow lowering preserves the distinction between Report rules and
native transport. Nonconstant index-generator bounds use 9.2.3.2, as do known
non-index generators and unbounded mathematical Integer generators. Real,
unknown/error types, unresolved module contexts, unavailable enum identities
and missing native StorageUnit bounds retain no reference. Case labels
outside a declared scalar subrange and invalid aggregate end markers use
9.2.2.2, and excess record-literal components in a case key use the same section
7 rule as other structured constants. The separate signed/unsigned carrier
test on case labels remains unreferenced. Discriminating case failures use
9.2.2.2 for an identified wrong source kind or a known nonvariant record;
missing record storage/layout, unknown/error types and Real remain on their
unreferenced paths. The final selected-variant lookup fallback is unreferenced:
the semantic helper already diagnoses nonuniform labels, while this fallback
also covers missing bindings, empty live selections and failed refined-type
recovery. Likewise, unavailable manifest case-key component payloads or record
variant metadata remain native constant-layout recovery failures.
Unsupported lowering forms, missing captured representations and missing
frozen discriminant inputs retain implementation diagnostics.

Set-constructor operand type errors use section 8, with Real operands left
unreferenced. Unbounded mathematical Integer as a set-element type also uses
section 8: it cannot be a subrange of the finite set base. This is separate
from native word-size limits. StorageUnit value
operators use 6.1.2, which defines no such operations; collection value
operators use 6.2.6. Real operator handling runs before both checks and
keeps its unreferenced diagnostics. Types containing collection state inherit
nonassignability under section 6; this covers assignment, constant snapshots,
value parameters, initialized variables and results. The state walk follows
variable components and stops at pointer types, so borrowed references do not
automatically become owned collection state.

Collection-containment overlap checks use 7.4 for user reference arguments,
arguments overlapping imported variables, and pairs of imported/exported
variables. This includes readonly bindings. File-operation arguments share
the overlap checker but explicitly select no Report reference; their separate
IO/file access and argument diagnostics remain implementation-library rules.
Duplicate explicit variable imports use 7.3.1: 7.3.3 gives explicit imports
the status of new declarations, and the declaration rule prohibits a known
identifier from being redeclared. Unknown collection relations continue to
be deferred, and no optional runtime overlap check changes.

Export signature validation uses 6.2.3.1 for inaccessible type dependencies in
exported variables, constants, routine parameters/results and converter
signatures. The same section covers a module exporting assignment despite a
final action, or assignment/equality despite importing variables. Allocation
failures in signature traversal remain implementation diagnostics. The
call-effect checker uses section 7 when a user routine's `var` import exceeds
the caller's access rights. It selects user routines through the shared
resolved-symbol classifier; built-in IO/file diagnostics retain their own
unreferenced paths. Declaration and access notes keep their existing wording
and locations without section suffixes.

Return expression types use section 9.1.3, which explicitly requires assignment
compatibility with the declared result. The common value check leaves Real
conversion errors unreferenced and preserves the result-declaration note.
Prototype marker validation selects 6.3 for the permitted contexts of `any`
and `unknown`, and 10 for `parameter` in routine formal types; the separate
check rejecting `parameter` in a prototype declaration also uses 10. The
backend's reference-range shape check uses the same 7.4 mapping as semantic
reference-argument checking, excluding built-in routines and Real. Dynamic
bound equality assertions keep their existing runtime output.

Opaque value-domain checking uses section 6.4 for distinct nominal types and
manifest argument differences, including parameters inherited from enclosing
exporting modules. This shared semantic path covers scalar and aggregate
domains; declaration notes remain unreferenced. Missing exported value
operations use 6.2.3.1. Assignment operand errors use 9.1.1, while Real
conversion and Real opaque-domain errors remain unreferenced. The backend's
combined aggregate compatibility checks still include native representation
conditions and are not assigned 6.4 by this mapping. Runtime type assertions
and dynamic bound checks keep their existing output.

Constant declarations pass section 7 to the common value check; variable
initializers retain their previous path. The check continues to exclude Real
conversion errors. Array literal component type and manifestness checks use
the same section, with Real-specific failures excluded. Constant projection
and static array/record literal lowering also attach 7 to invalid grouping
and component counts, independently of which path detects the malformed
initializer. The runtime-aware lowering path adds the reference only when it
reports a compilation error; emitted runtime messages remain unchanged.
Native element-domain limits, dynamic-layout restrictions, type-defined
record constant equality and the combined record scalar/manifest diagnostic
remain unreferenced pending separate review.

Scalar standard functions select their section from the resolved intrinsic
symbol: global `Abs`, `Odd` and `Chr` use 6.1.2, while receiver components use
6.1.1, which defines the operations also inherited by subranges. Real operands
and Real component receivers do not acquire a reference. Constant character
domain failures remain unreferenced because the character set and ordering
belong to the implementation profile. The shared constant `Ord` failure path
also remains unreferenced because it includes native-carrier overflow. These
annotations do not change scalar evaluation, runtime checks or argument rules.

The lexer routes its diagnostics through the same section map while retaining
the token buffer's error count and its existing stream API. Malformed UTF-8
and generic invalid character literals remain unreferenced: those paths also
cover encoding rules of the current compiler profile. String escape failures
are distinguished at the source character before scanning, rather than by
diagnostic wording. Real exponent/suffix errors, allocation failures and
native Integer width limits have no Report reference.

Field-reference selection checks the receiver's nominal identity and defining
scope chain. Built-in shapes remain unreferenced even when reached through a
user alias; the RealMath alias regression exercises that boundary. Unknown
array-standard components retain their previous diagnostic path. A pointer
whose required collection context cannot be resolved does not automatically
receive a language-rule reference. Collection object Integer-carrier limits
and frozen machine-profile restrictions remain implementation diagnostics.

Forward types use section 6; routine forward declarations and routine-body
closing names use section 10's common routine-definition rules. Ordinary
record and module endings use their own type sections. Machine-record
endings remain unreferenced until their separate context is reviewed.
Unknown names and a formal referenced inside its own type are not assigned
a new reference by this block. General state-dependent calls in type
definitions refer to section 6; 6.2.3.2 is reserved for module-import rules.

Operator groups are selected from the AST operator, independently of error
wording. Real operator errors and native Integer overflow stay on the
unreferenced path. A well-typed membership expression rejected only because
its Integer index type is unbounded also retains an implementation diagnostic
without a report reference. Constant evaluation adds 8.1.1 to a zero `div` or
`mod` divisor without changing lazy Boolean evaluation or overflow handling.

`semantic_call_report_section` distinguishes user functions and procedures
and leaves built-in operations unreferenced. Value-parameter type checking
uses that classification; nonidentical scalar types on reference parameters
use the binding rule in 7.4. Real conversion errors remain unreferenced even
when the callee is user-defined. Projection and bound-expansion paths share
`semantic_prototype_report_section`, so the same prototype arity failure has
the same reference whichever path detects it. Built-in prototypes other than
historical String remain on their ordinary diagnostic path. These mappings do
not claim that all other
prototype argument-domain or routine-call diagnostics have been assigned.

Non-Real Boolean guard errors on `exit` and `return` also use 9.1.3.
The common value-type check accepts an explicit optional section from its
caller; Real conversion diagnostics retain their original unreferenced path.
Shared end-marker validation distinguishes statement arms from record-variant
arms: the former use 9.2.2.2, the latter 6.2.2. Preconditions, postconditions
and invariants do not inherit the `assert`
statement's reference merely because they share an expression checker.
The compiler's finite native Integer carrier limits retain unreferenced
implementation diagnostics. They must not acquire a report reference merely
because they are diagnosed while checking an array, set or subrange declaration
or arithmetic expression.

This is selected compile-time coverage, not a completed assignment of every
compiler/runtime diagnostic to the report. Check the actual rule in both
report forms before adding a mapping; do not invent report sections for
extensions. Real diagnostics do not need a section reference. File and
operating-system errors need operation/path details. The reference regression
script checks every listed section and negative controls for Real and I/O;
direct API tests preserve error counts, locations and declaration notes.

The array-layout fallback uses 6.2.1 for known forbidden index kinds, including
StorageUnit. Its mathematical Integer finite-storage requirement, Real and
unresolved contexts retain no reference. An `AggregateTransferPlan` carries a
6.4 reference reason only when a rank or packing difference establishes it,
using the shared known/non-Real element filter. Native signedness differences
or failed native element comparisons alone do not supply that evidence.
The rejection predicate, transfer modes, destination notes and runtime bounds
checks remain unchanged.

The conditional structured-literal component guard uses section 7 for a known
FIXED/VARIABLE classification, excluding Real/error/unknown expression types
and cached evaluation errors. It reads only the existing cached payload when
choosing a reference. UNKNOWN classification retains no reference. Missing
scalar payloads, unavailable literal subrange endpoints, failed default-variant
recovery, converter aggregate registry lookups and module-element dispatch
inconsistent with the prepared layout retain internal diagnostics.

Implicit argument inference recovers direct bound markers and matching saved
prototype/profile/descriptor inputs. It does not invert arbitrary expressions.
Its scalar/collection, array/record and module inference fallbacks retain
implementation diagnostics and their matching-prototype suggestions. A failed
lookup does not by itself prove a specific Report prototype or routine rule.
Likewise, `module_identity_error` reports only missing prepared defining types,
scopes or declaration identities; actual opaque identity mismatches have a
separate conditional 6.4 path.

The frontend's explicit module-state check uses 6.2.3.2 when a user routine
called through a type namespace imports variable state from its declaring
module. The Report explains those imports as additional arguments taken from
the selected module instance. Stateless calls through the type remain valid;
standard-library routines retain no reference. The backend module-instance
helper applies the same reference only when its selected user routine has an
explicit variable import in its own declaration module scope. Receiver or
invariant flags alone do not prove this rule. The helper uses 7.2.2 for an
explicit variable field selected through a known user module type. Constants,
value receivers, unqualified missing captures, builtin identities and unknown
contexts retain no reference. A bare zero-argument function call regression
exercises the backend state check, alongside the explicit-call witnesses.

A module-array constant whose source has a known non-module element type uses
6.4 only for an identified user module type, excluding Real, builtins (including
their aliases) and unresolved contexts. Missing module namespace recovery
for TYPE_OTHER remains unreferenced. A record initializer's identified ordinary
user function without a result uses 8.2 at the callable guard; unsupported
standard functions and missing declarations retain no reference. Source value
checks can reject the initializer before that guard is reached. The separate
record-initializer name/dependency whitelist remains an implementation limit.
Likewise, open collection reference remapping, absent enclosing constructor
contexts, recursive native module layout emission, missing module argument
receivers and mismatched native/aggregate transfer tags retain their support
or internal-state diagnostics.

Native receiver recovery during module type-context preparation, array type
owner retention, reference-context storage and snapshot copying is different
from this explicit source check. Missing `ModuleInstance` lookups do not prove
that the source denotes a type namespace. Keep those guards unreferenced,
including the call fallback whose wording asks for a directly named receiver:
the resolver also handles function results, indexed modules and saved bindings.
Similarly, aggregate accessibility checks test global/current-owner/captured
storage, and binding emitters recover native scalar/module targets after the
frontend's separate source binding checks. Preserve these storage and context
guards without attaching a general field-designator or binding reference.

Selecting `ItsType` on a known non-Real type rather than a value uses section 6.
The separate requirement to bind temporary values to a named variable or
constant is an implementation context restriction and remains unreferenced.
Collection `size`/`alignment` suppression follows the explicit collection
distinction in 6.2.6 rather than the general type-component rule. The machine-field
representation whitelist, including its deliberate pointer exclusion, remains
part of the frozen machine profile.

Generic legality-model diagnostic wrappers validate operation/operand IDs,
execution and evaluation sites, provenance maps, captured values and control
frames. They do not diagnose the corresponding source-language rules.
Their allocation, consistency and report-stream failures remain unreferenced,
as do rejected C-generation observer callbacks. Preserve first-error handling
and source-span remapping when changing these wrappers.

The parser's logical recursive-descent decisions are implemented using
explicit continuation frames for source-dependent depth. The AST event
builder also uses dynamic frames. Do not reintroduce fixed 256-entry stacks
or recursion proportional to source nesting. Preserve parse-event ordering,
token ranges and failure recovery. Expression-only probes use an isolated
parser state and must not recursively launch declaration/constant probes.

Shared graph traversal helpers include `worklist.h`, `node_chain.h` and
`ast_pairs.h`. Their allocation routines check overflow. A visited set for
a DAG differs from an active-path cycle detector. Shared children are legal;
seeing an already completed node must not be treated as a recursive cycle.

### Diagnostic reference review

The completed review covered 803 previously unreferenced call sites,
captured on 2026-12-15. The maintained summary and reporting policy are below.
The inventory includes error-level `diagnostic_emit`, `cgen_error`, the local
`error` helpers in the lexer and constant evaluator, and the unreferenced
`require_value` and `runtime_literal_reject` wrappers. Notes, declarations of
the reporting functions, and already report-aware calls are excluded.

| Category | State | Call sites |
| --- | --- | ---: |
| Compiler allocation failure | Excluded | 270 |
| Temporary-file or source-file I/O | Excluded | 26 |
| Internal lifecycle, ownership or representation guard | Excluded | 198 |
| Compiler extension or supported implementation profile | Excluded | 147 |
| Verified language rule with reference and regression evidence | Mapped | 162 |
| **Total** | **641 excluded, 162 mapped, 0 open** | **803** |

All 803 baseline rows have completed their Report-reference review. Conditional
mappings record both the language rule and the branches that remain without
a reference. Exclusions state their implementation, internal or system reason.
The backend pass inspected failed lookups for prepared instances,
captures, prototype inputs, native views and frozen contexts; explicit lowering
support boundaries; native size/carrier limits; and file/stream failures.
Real and implementation-library IO/file contracts retain no reference. Two
literal-rejection wrapper calls always pass `conditional=true`: they emit
runtime checks rather than compilation errors, so no compile-time reference
is added there. Runtime output remains unchanged.

The shared scalar, aggregate and module overlap wrappers receive an explicit
reference policy from their callers. User bindings, reference arguments and
variable import/export pairs select 7.4; standard/file callers select NONE.
Runtime pointer/interval checks keep their original strings, flags and tests.
No message-based inference or global reporting state is used.

Any-variant record literal initialization without a default uses 6.2.2 only
for recognized literal input. Unsupported recovery of a nonliteral typed value
retains no reference. The native assignable-record check uses 6.4 only when
an identified packing difference proves it; other native matching failures
remain unreferenced. Conditional runtime rejection does not add a suffix.

Constant evaluation detects ACTIVE cache dependencies across symbols and
aggregate payloads. Member resolution combines symbol-chain step limits and
active-frame recurrence while following aliases, values, routines and bindings.
Neither graph-state guard alone identifies one specific source declaration or
scope rule. Both retain internal diagnostics and their existing failure state,
notes and lazy/deferred behavior.

New or changed diagnostic paths require a fresh rule/context review.
Shared emitters, repeated backend checks, conditional message
selection and generic parser emitters prevent a one-to-one correspondence
between call sites, distinct messages and possible execution paths. In
particular, the 43 mapped Report sections are a measure of breadth, not a
completion denominator. This cohort does not count runtime-library messages
or every branch behind a reporting wrapper as separate work items.

Inspect the source context and both Report forms before adding a reference.
Require a justified rule and regression evidence, or an explicit reason for
retaining an unreferenced diagnostic. Mixed paths may require a conditional
reference. Allocation helpers and other dynamic emitters require their
callers to be considered when their behavior changes. Completion of this
review is not a percentage of total language conformance.

### Literal and AST hazards

Literal classification is not permission to manufacture a temporary AST
whose children or `next` links are interpreted as owned persistent nodes.
The code review found and repaired a lifetime error in a local literal
pair path. Preserve original AST ownership and the existing child/pair
iteration contracts. A structural singleton, a parenthesized expression
and a linked component list are not interchangeable representations.

Lexical policy must come from current code and the later chapter findings,
not the earliest source-profile note. Raw tabs and LF/CRLF inside literals
are rejected; standalone CR is accepted as character 13. Numeric character
escapes require a machine-dependent module even in expressions that will
not execute. UTF-8 decoding is shared; an escape denotes a Unicode scalar,
not a UTF-8 byte sequence. Keywords remain case-sensitive and brace comments
do not nest.

### Allocation and error paths

Destroy partially built scopes, work stacks, descriptors and source units
on every handled failure path. Do not let an unsuccessful child traversal
leave generator output, context bindings or cleanup pointers pointing at a
temporary local object. Fault-injection tests are intended to exercise these
restoration contracts, not merely successful compilation.

## Names, rights and semantic convergence

Semantic analysis distinguishes declaration structure, name resolution,
member resolution, prototype application, binding rights, expression types
and concrete code-generation obligations. Do not collapse these phases
because a single smoke test reaches the same final type.

An unused open generic definition may retain symbolic information. A concrete
declaration, application, call, index, assignment or comparison must finish
its required static checks or emit its intended runtime check. Deferred
counters are observations of one analysis pass, not counts of unique
features, unresolved bugs or a proof of completeness when zero.

The earlier audit classified 42 causes: ten type, five member, ten binding
and seventeen bound-related causes. The central binding counter exposes ten
reasons. Its purpose is traceability to a final checking point. The final
member/binding pass must run after the last type instantiation even if an
earlier iteration reported no binding deferrals. Newly reachable projections
can introduce obligations later.

### Convergence and final checks

Only actual binding progress should drive another semantic iteration.
Discarded helper projections are not new semantic work. Counting them once
caused nontermination for a local module alias whose condition selected a
record argument through a module constant. Retain a reproducer for this
class rather than treating all nonzero counters as errors or looping until
an arbitrary iteration count expires.

| Concrete obligation | Final checking location |
| --- | --- |
| Assignment/value parameter/result compatibility | Shared value-transfer paths |
| Applied bounds and saved type arguments | Substitution and frozen type-value preparation |
| Array/record literal shape and fields | Concrete declaration/literal preparation |
| Calls, indices and type applications | Concrete expression/call preparation |
| Finite index/set/module generators | Generator lowering and expression typing |
| Case labels, overlap and closing markers | `case_rules.c`, constant evaluation and statement checks |
| Opaque operations and exports | Type access plus concrete operation preparation |
| Member existence and visibility | Final member resolution |
| Stored reference rights and call effects | Binding and call-contract checks |
| Unknown reference overlap | Call or scope-entry runtime checks |
| Concrete variants/layouts | Type/record-model and descriptor preparation |

### Access policies

Public visibility and private implementation structure are separate.
Following an internal alias must not bypass an export policy. Readonly
cannot become writable through inference, a saved type, a returned owner,
a reference argument, field selection or a reexport. A copied value and a
borrowed binding have different policies; do not silently insert a copy
as a rights escape hatch.

The nonoverlap rule is applied separately within each import/export list.
Forwarding an imported variable through a bound exported name is allowed
without strengthening rights. Statically known violations stay errors with
checks disabled; unknown overlap uses the existing optional checks.

Ordinary functions do not accept `var` or `readonly` formals. Procedure
reference arguments must designate suitable variables. Those restrictions
are distinct from a function's permitted read-only captured inputs and from
the construction of its named result variable.

## Type views and definition environments

### Keep four different questions separate

A type access can ask for its public view, implementation shape, visible
identity or saved concrete metadata. They are not one normalized answer.
`type_access.h` supplies `TypeAccess`; `members.c` exposes
`SemanticTypeView`. Navigation and policy are shared between semantic
analysis and the backend. The query itself must not evaluate argument
expressions or invoke a receiver routine.

A selected namespace may export a type whose body belongs to another
namespace. Its exporter is not necessarily its declaring owner. A concrete
value-based selection can require stored metadata even where a symbolic
view is enough for checking exports. Array dimension removal must retain
the correct outer argument environment.

No universal replacement type graph or generic heap module box was introduced
to solve these questions. Retain role-specific searches for metadata source,
opaque public type name and concrete definition receiver.

### Prototype application and snapshots

A genuine application binds constant actual arguments once at its definition
point. A named type binding is reused by variables of that type during the
same execution; re-executing the declaration creates a new binding.
Captures, returns and projections read that binding rather than reevaluating
the original source expression.

`DefinitionPlan` records inputs and preconditions in evaluation order,
including their supplying namespace, saved intermediate receivers and
whether they belong to a body or exported definition. Capture analysis and
definition emission filter the same plan. `DefinitionContext` carries the
environment together with its owner. Avoid rebuilding independent argument
lists in each emission phase.

`TypeValue` and `CallBinding` carry concrete frozen inputs and their actual
formal bindings. Some historical reports mention a removed additional
TypeValue cache; the relevant invariant is that there must not be another
mutable owner/scope/emission cache duplicating the authoritative bindings.
The current structures can legitimately have that name while serving the
shared value contract.

Saved type contexts share parameter bindings; independent value copies own
their value components. Sharing a context does not add language pointer
references. The last logical owner releases its contained component
references; a physical borrowed view may retain required storage longer.
Keep that distinction visible in reference-count tests.

### Local and opaque identity

Each execution of a local opaque declaration has its own identity.
Compiler-side copies of an AST or a specialization are not new language
activations. Conversely, equal C layouts, identical literal arguments or
syntax-equal paths cannot make distinct declaration executions compatible.

Compare the meaningful extended parameters of the concrete type, not every
syntactic prototype argument at every point. Transparent aliases and
qualified reexport recipes need not introduce extra opaque parameters.
The reexport ABI repair removed redundant captures for unused transparent
alias parameters while retaining the actual declaring owner's inputs.

### Projection and open collection inputs

`ItsType`, `IndexType`, `ComponentType`, `BaseType` and `ObjectType` preserve
concrete contexts through arrays, record components, module arrays, returns
and aliases. Empty arrays still have type information and must not require
an existing first element as a metadata source.

`ObjectType` reads already known inputs from the collection definition.
`New` supplies only genuinely open inputs. Open saved module definitions
have internal placeholders without language references; allocation installs
the actual binding before construction, so initial actions never observe
placeholder values.

Synthetic constants such as typed `nil` carry value/type information even
without a reusable source spelling. Re-parsing generated text is not an
acceptable reconstruction of their value.

## Constants and native scalar arithmetic

Manifestness is separate from evaluability and optimization. A pure ordinary
function call is not manifest. A constant initialized from a variable is an
immutable snapshot, not a manifest expression. The classification of record
constant fields follows their definition, not simply whether the receiver
happens to be a variable. Preserve short-circuit evaluation when determining
whether an invalid operation actually executes, while enforcing unconditional
static restrictions such as the numeric-escape module rule.

The current integer carriers are signed/unsigned 64-bit words. `Integer`
is the report's mathematical type, not an arbitrary-precision runtime
container or variable storage type. Transporting an unsigned actual through
an Integer parameter does not grant that expression the extended-operand
guarantees associated with suitable finite types in report section 8.1.2.
A potential result domain containing both negative values and all very
large unsigned values cannot fit one statically selected 64-bit carrier.

For mixed multiplication/division, use unsigned where the signed operand
is proved nonnegative; otherwise the signed result range applies. A small
unsigned-carried product is not automatically an extended operand for every
later sum. Preserve carrier planning independently of extended-operand
classification. The modulus follows the dividend's sign. Shared
`scalar_operations.h` operations avoid accidental host-C undefined arithmetic
and implement the checked/unchecked policy.

Concrete scalar bounds are frozen at local declaration or routine activation.
Earlier actual parameters are bound before preparing later dependent formals.
Recursive calls must not accidentally reuse the previous activation's bounds
because their AST is equal. Function result domains are checked in the
producing call; the caller must not recompute them using dead formals.

### Strings and Real representation

`standard_strings.c` defines StringIndex, String and their standard
components. String is a packed Char array with an explicit length, not a
C string. Decode UTF-8 once through the shared scalar helpers; preserve null
characters as values and reject them only where an API, such as filenames,
requires that restriction.

The Real extension is opt-in throughout loading, lexing, semantic analysis
and generation. Its representation must be bit-transported through described
scalar storage, not converted numerically through integer words.
`real_runtime.h` verifies the binary64 target and supplies explicit checked
conversions. Conversion checks precede C casts, reject NaN/infinity/range
errors and remain mandatory without optional language checks.
`real_math.h` is compiler metadata for the builtin operations, not an
installed runtime header. Generated programs use the runtime helpers and
libm. No fast-math assumption or implicit integer/Real mixing is introduced.

## Backend organization and emission

`cgen.h` is the backend's main entry interface. `cgen_internal.h` carries
shared compiler-only state and internal declarations; it is not installed
as a public interface. Feature files share that state rather than copying
another generator or inventing a second runtime object model.

| Area | Source units |
| --- | --- |
| Orchestration, staging, lifetime of compiler state | `cgen.c` |
| Expressions, integer operations and case values | `cgen_expressions.c`, `cgen_integer.c`, `cgen_case_values.c` |
| Statements and common control-flow exits | `cgen_statements.c` |
| Concrete values, assignments and literals | `cgen_values.c` |
| Type preparation and native/structured layouts | `cgen_types.c` |
| Record helper bodies and initializer environments | `cgen_record_helpers.c` |
| Descriptors and saved definition environments | `cgen_record_descriptors.c` |
| Scalar domains, conversion bounds and signedness | `cgen_scalar_profiles.c` |
| Ordered type inputs, binding, freezing and lifetime | `cgen_type_values.c` |
| Routine analysis, capture/result interfaces and calls | `cgen_routines.c` |
| Module frames, values and structured traversal | `cgen_modules.c`, `cgen_module_frames.c`, `cgen_module_walk.c` |
| Definition plans, bounds and bound objects | `cgen_definitions.c`, `cgen_bounds.c`, `cgen_bound_objects.c` |
| Collections, pointer types, I/O, machines and fixed storage | The corresponding `cgen_collections`, `cgen_pointer_types`, `cgen_io`, `cgen_machine` and `cgen_fixed` files |

The final `cgen_types.c` split left its existing consumer facade
`cgen_types.h` intact. Fifteen actually shared helpers are declared in
`cgen_types_internal.h` with the `cgen_type_` prefix; other helpers remain
file-local. `cgen_record_helpers.h` exposes the two necessary preparation/
emission entries. The split moved 242 functions without changing their
bodies apart from intended linkage/name changes. It introduced no new
runtime structure or preparation pass.

### Prepare once, then emit

The code review reduced repeated decisions by extracting named operations,
not by mechanically replacing long `if` chains with dispatch tables.
Expression generation retains an explicit evaluation stack and central
state transitions. Its handlers perform coherent operations such as
standard evaluation, converter preparation or call completion.

Array declaration paths share classification and preflight information.
Their storage and ownership endings remain intentionally different where
required. A grouped initializer is evaluated once, including stored module-
array contexts; do not merge paths by accidentally duplicating a receiver
or initializer. Empty declaration groups and inactive branches still need
their specified evaluation policy.

Captures use shared operation preparation while parameter and result
preparation remain distinguishable. A named function result is a constructed
variable, not a constant snapshot. An abstraction helper, a type condition
and a user expression also have different evaluation points even if they
share the same syntax node.

### Staged output and failure restoration

The backend stages globals, helper functions and program output in temporary
streams. It must not publish a partial translation as a successful output.
The driver additionally stages its final C/program file next to the target
and renames it only after all required generation/compilation steps succeed.

`cgen_copy_output` checks an existing input stream error before flushing and
seeking it. `rewind` would clear an error flag and could hide an earlier
failed staged write. Preserve the `ferror`, `fflush` and `fseek` failure
checks rather than treating repositioning as an infallible operation.

Record helper emission restores both `g->out` and `g->borrowed_values` when
a temporary stream cannot be created. Routine-body emission saves incoming
cleanup state; ordinary, check-module and error exits converge on stream
closure and restoration of the saved output/cleanup context. Do not leave
`g->cleanup` referencing a local cleanup object after the routine returns.

The resource test injects failure at all seven temporary-file creation
points and also checks staged stream read/flush/seek failure. The special
fault build substitutes the record-helper object as well as the core,
type and routine objects. When moving a fault point into another file,
update the substituted object list; otherwise the test can silently stop
covering it.

## Values, layouts and descriptors

### Compiler views are not runtime payloads

`cgen_value.h` defines `ValueTypeInstance`, `ValuePlace` and `ValueOperand`.
These are compiler-side descriptions. Do not add their information to every
generated value merely to simplify a query.

`ValueTypeInstance` separates semantic type, source record template,
concrete record/array layouts, frozen parameters and signedness.
`ValuePlace` identifies a native value or existing aggregate storage and
its owner, flags, readonly status and global/lifetime properties.
`ValueOperand` preserves an already evaluated scalar or an aggregate place,
including the original operation's diagnostic site. A scalar expression
must not be evaluated again to reconstruct its place.

`AggregateStorage` covers arrays and records. A record can use the same
contiguous one-element storage machinery; `aggregate_is_record` encapsulates
that distinction. `aggregate_representation` derives whether the value is a
native array/record or uses a described element/layout. Dynamic array bounds
alone do not force every element to be accessed through a dynamic descriptor.

### Semantic type versus physical payload

`record_type` is the expected semantic type. `payload_type` is the actual
storage layout when these differ. `aggregate_payload_type` selects the
appropriate descriptor for memory operations; type inference still uses
the semantic view. Keep this distinction through captures, refined variant
views and function results.

`record_model.c` compares source-level base definitions, including inactive
variant arms, without emitting C or requiring generator layouts. Its pair
worklist closes recursive back-edges while retaining all other outstanding
conjunctive checks. A seen pair does not prove every remaining field equal.
Out-of-memory remains distinct from type inequality.

The generator separately emits checks for concrete extended parameters
that cannot be compared statically. `ValueReadReason` distinguishes reading
a value from returning an initialized result; do not select semantics by
matching the wording of a diagnostic.

### Runtime described values

`EucRecordType` holds concrete dimensions, bounds, offsets, strides, sizes,
alignment, initialization-flag counts, frozen extended parameters and the
required initializer/context information. `EucRecordValue` represents an
existing described value location. Static field definitions, names and
source filenames referenced by generated descriptors need adequate lifetime.

Described storage uses contiguous payload plus initialization metadata and
shared type/context ownership. Avoid a heap allocation per field or bitfield.
A type graph can share children and can contain legal recursive references;
its retain/release and traversal logic must not recursively expand it
without cycle handling.

Readiness, compatibility, initialization and copying are separate operations.
The common compiler paths are `value_initialize`, `value_ready`,
`value_compatible`, `value_copy` and assignment/return preparation through
`value_assign`. Bindings retain their own alias operations. A copy must not
silently overwrite the destination's binding management data.

Before a checked whole comparison or copy, required initialization checks
must cover the complete source rather than relying on a payload operation's
early exit. The payload core should not repeat that check at every scalar
leaf once it has been established at the correct operation boundary.

### Defaults and frozen environments

Default expressions can depend on earlier fields, prototype inputs and
saved initializer captures. Preserve the original declaration order and
its evaluated environment. Returned anonymous record types can transfer
that environment to the caller. An owned record input must not also be
stored as an unrelated external initializer import, because that shifts
metadata slots when open inputs later become concrete.

A `RecordEmission` scope owns compiler-side descriptor memos and restores
the previous emission mode. Component indices captured during layout
formation should be reused instead of repeated linked-field lookup. Memoize
only with keys containing every context that affects the answer.

## Routine interfaces and calls

### One ordering contract

Argument classification chooses `ArgumentPassing` once per actual; result
analysis chooses `ResultPassing` once per routine. Later signature and call
emission reuse that decision. Do not infer it again from the current mutable
generator context.

The shared result-interface emitter defines the order of hidden result
channels for declarations, calls and local forwarding. Capture interface
emission likewise drives both signature parameters and actual capture
arguments. Depending on representation, the interface can carry payload,
flags, dimensions, concrete type/context, owner scope, receiver and
invariant hooks. The concrete generated signature is the ABI reference.

The fixed ABI test checks 48 cases of channel ordering. A helper extraction
must preserve all three forms: declaration, invocation and forwarding.
Checking only generated parameter count or a successful trivial call is
not enough.

### Prepare actuals before calls

Prepare each receiver and actual once in the specified order. Bind earlier
actuals to formal names before preparing later dependent formals. Distinct
observations of the same routine call or AST node are not interchangeable
with a reusable pure subexpression. Captured bounds may be reused only
within their correct activation and definition binding.

Native reference arguments retain the concrete address, initialization
flags and required type/owner information. Check overlap against previous
reference arguments and imported variables through the shared checks;
scalar and structured region calculations remain appropriately specialized.

Saved arguments and consumed owners must survive until all checks and the
call complete. Do not prematurely release a temporary module receiver
while a reference to one of its fields or saved type contexts remains live.
An existing function result can transfer ownership directly where valid;
an unnecessary temporary retain can violate a language reference maximum.

### Routine bodies and exits

Forward declarations supply the original condition nodes, while the
completed definition supplies lexical checking policy. Conditions run at
the intended activation boundaries. Early returns join the common
postcondition/result/cleanup exit. Module initial and final actions reuse
these normal routine interfaces rather than a second lifetime mechanism.

Machine routine wrappers keep ordinary semantic preparation and checks;
the native entry differs only at the actual body invocation. Imported
stored values needed by native code must remain in the signature even
where a Euclid expression does not otherwise reference them.

## Modules and stored contexts

### Native frames and explicit views

Modules retain native C frames. `ModulePlace` joins stable storage with the
current module view, visible identity and reference environment. Address
kinds distinguish result, startup instance, self, outer receiver, field,
parent, local storage and existing pointer. Do not encode these distinctions
as repeated ad hoc AST reconstruction.

Routine specializations use an explicit context rather than mutating a
module instance and restoring it later. Array element layouts similarly
use their binding owner to select the current element view, rather than
temporarily rewriting shared element types. Legitimate local result/storage
preparation can still establish its own concrete storage description.

### Value copies, views and assignment

A module constant and a value parameter are independent value snapshots.
A binding or reference argument borrows an existing instance. Whole
assignment preserves the destination's bindings. Invariants, finalization
and reference ownership follow those distinctions even where payload
layouts are identical.

Module arrays and nested module fields use the same saved declaration
contexts. A fresh `ItsType` instance is constructed with its own instance
state from the saved definition; it is not an alias of the source instance.
An empty array still has a concrete element context. Result and copy
preparation must retain that context even if it outlives the original
syntax scope.

Defaults and grouped initializers run once at the appropriate declaration
point. Capture analysis and emission must use the same prepared initializer
information. One previous defect evaluated a stored module-array initializer
more than once; the corrected path has explicit regression controls.

### Invariants and lifetime

Construction and cleanup preserve component/declaration order and reverse
lifetime order. Outer owners, child modules and returned contexts retain
required invariant hooks. A method may temporarily violate its own
invariant; filtering must not also suppress unrelated outer-owner checks.
An owner without an invariant can still need to forward the outer
invariant chain.

`cgen_module_walk` provides stable field, namespace and receiver traversal.
Field events distinguish entry, field and exit. Original written roots
retain their identity so an evaluated function result can be reused.
Owning module operations preserve open C loops, array/component order and
definition context in explicit frames. Never store an AST child address
inside a reallocating traversal-frame array.

### Module representation is not its C frame

The standard payload layout excludes private receivers, captures, type
contracts, initialization flags and ownership administration. Empty payload
has size zero and alignment one. Array payload stride uses that language
layout, not `sizeof` the compiler's private frame.

The external module field plan describes payload fields and original binding
descriptors, not arbitrary serialized C pointers. A binding descriptor uses
the agreed two words; immutable type inputs remain in the concrete target
context. A layout being describable is not proof that every decoder or
converter operation is implemented.

Supported decode/encode paths use the common field tree and existing scalar,
array/record and module adapters. Decoding constructs required storage and
initialization metadata without rerunning field defaults or module actions.
Invariants are checked after the complete value has been read. Large or
runtime-sized external buffers are not allocated on an unbounded C stack.
Do not generalize these existing paths beyond the frozen machine profile.

## Collections, references and zones

### One representation, several policies

Ordinary, checkable and counted collections share object entries and a native
one-word pointer representation. A pointer denotes an object entry, not
necessarily the address of its payload. `Index` uses that entry address as
an unsigned word; nil has index zero. Do not reinterpret a control address
as a payload address.

Each collection declaration execution has its own identity. Object type
contexts and instances are compared through the same saved binding contract
as other prototype applications. Ordinary collections require explicit
release and do not acquire a hidden scope-wide object collector. Counted
and checkable collections track the designated language references, including
bindings to dynamic variables. Counted release occurs at zero; checkable
`Free` requires exactly one reference. Ordinary `Free` is restricted to
unchecked scopes; counted collections have no `Free`. A successful explicit
release sets the pointer to the collection's nil.

The standard zone allocates the entry, initialization flags and aligned
payload together. Live objects of the same concrete type share a saved type
context. That context's bookkeeping counts objects, not language pointer
references, and the last object releases it. User-zone storage is checked
for a nonnil block, required alignment and valid ownership before use.
A zone's storageBlocks, Allocate and Deallocate methods follow ordinary
module imports and rights.

No cyclic garbage collector is present. An unreachable reference cycle is
not automatically collected; do not hide that language-level property with
extra implementation retains and call the result a leak fix.

### Reference transactions

`EucReferenceTransfer` computes net reference changes before publishing
them. A transfer can consume a source owner, retain new children and retire
old objects. The transient implementation ordering must not expose an
artificial extra language reference that violates a maximum.

`euc_collection_reference_commit_guarded` publishes net counts while keeping
retiring objects alive. `euc_collection_reference_guard_end` restores the
previous drain state and only then allows retirement to continue. Nested
transfers preserve the outer guard. The protected period includes checks
that still need the target view or its type description after its last
logical reference was removed.

The common runtime value transfer and emitted backend transfers use the
same operations. A hand-written backend retain/release sequence once allowed
freed type data to be inspected; do not duplicate transaction semantics in a
new assignment, literal, parameter or module-array path.

Scalar stores can retain their direct operations. Where optional checks are
omitted, the existing direct commit can remain appropriate. The important
contract is that every observer/check sees valid data and the intended net
counts, not that every transfer use the most expensive helper.

### Iterative retirement and physical views

Destruction is iterative across object and context graphs. A chain of
objects must not consume one C call frame per link. Pending type data and
borrowed storage views need their own physical lifetime where a logical
reference count can legitimately already be zero.

A saved type context, a physical lease, a language pointer reference and an
owning value component are four different things. Keep their accounting
separate. A schema/declaration lookup also must not reevaluate a pointer
expression to obtain its concrete collection identity.

### Static noncopyability

Collection state is not a freely assignable value. Shared structural
classification follows all relevant arms and nested array/record/module
components, stopping appropriately at pointer indirection. A known active
variant cannot be used to bypass noncopyability in another required arm.
Both inferred and explicitly typed values use the same rule.

The runtime fallback for a noncopyable native module adapter is unconditional;
turning optional checks off must not silently omit an illegal copy. Legal
reference/readonly argument paths remain available and must not be rejected
merely because value copying is forbidden.

## Variants, bindings and machine layouts

### Variants

A runtime variant-family description has common fields, the tag domain,
alternatives and label intervals, a default tag if present, and separate
management offsets. Layout construction checks all required types even when
one arm is currently active. Value readiness/copy/comparison selects the
active arm rather than reading inactive payload.

Assignment to an `any` destination selects the arm from the source, checks
component compatibility, snapshots overlapping sources and transfers old/new
references safely. A fixed-tag reference is not an unrestricted mutable
family binding. Without a default, the tag remains uninitialized until a
whole-value operation establishes it; common fields can still be accessed
according to their own initialization state.

Tag ownership search follows the designated own declarations, anonymous
records, array elements and variant arms. It must not accidentally include
all referenced named types. Direct `parameter` and alias-bound inputs can
have different marker meaning. Tag-expression memoization keys contain both
the AST node and marker context. Active cycles are invalid; completed shared
subexpressions can be reused. Both operands still receive their required
validation even if one already fails.

### Bindings and exact targets

Bindings preserve concrete variable identity, access mode, initialization
state and owner. A field binding's administrative words are not copied as
if they were ordinary payload. A destination's own established bindings
survive value assignment. Discriminating bindings retain and release their
variant lock at the right scope boundary; exiting an inner loop does not
release an outer binding.

`external_bindings.h` represents proven external storage using the agreed
logical target plan. A byte position alone cannot identify an arbitrary
logical object. Interior bytes, one-past positions, missing logical targets,
ambiguous selectors, mismatched types and strengthened write rights are
rejected. Empty objects and overlapping numeric addresses still require an
unambiguous logical target where the contract demands one.

Do not make a resolver silently choose a different target from the stored
one. Encode/decode checks must agree about the selected storage, type and
rights. Foreign storage without a resolver or proven layout is not made
valid by passing the same numeric address twice.

### Machine records

`machine_layout.h` and `native_storage.h` centralize checked byte/bit extents,
strides and alignment arithmetic. Distinguish overflow from unsupported or
unknown layout. Size zero does not imply alignment zero; empty payloads must
not spuriously enlarge a containing representation.

Machine fields use byte views with bit offsets and widths. Scalar access
masks just the affected bytes; it does not rely on host C bitfields or
unaligned typed C loads. Nested views retain their bit offset. For matching
aligned layouts fast copies are still possible; shifted or differently
represented whole values use logical component operations.

Bit zero is the low bit of the selected byte. Signed representation is
two's complement. The highest occupied bit determines size; `at 0 bits
0 .. 7` occupies one byte. This is an explicit interpretation of a printed
report formula, not an OCR correction. Size is separate from alignment and
array stride. A one-byte object aligned to 64 has array stride 64.

Positions and alignment must be manifest. Only the final variable field
may have the permitted runtime bit bounds. Preserve its frozen concrete
extent and the existing overlap/minimum-width checks. Empty bit ranges are
valid only for genuinely empty storage requirements.

### Keep the machine boundary frozen

The supported profile is specified in the user manual. Do not extend it
merely because a new type now has a computable layout. Payload layout,
concrete type identity, original bindings, storage provenance and ownership
are different prerequisites. Known live pointer targets are not arbitrary
foreign pointers. Integer addresses do not retain an object.

Native `code` bytes are emitted in source order as values from 0 through
255. The ordinary wrapper still handles Euclid preparation and checking;
the native body obeys its concrete generated C signature. Hidden result,
receiver, capture, owner, initialization and type channels can all matter.
No generic reconstruction of compiler frames, callbacks or arbitrary FFI
is implied. Machine instructions themselves are not sanitizer-instrumented;
their C wrappers and runtime operations can be.

## Checking policy and legality export

### Design rationale and source precedence

The 1977 paper *Notes on the Design of Euclid* explains why the language
combines compiler checks, legality assertions and explicit restrictions on
aliasing. It is a design rationale, not a replacement for the 1981
CSL-81-12 Report used by this compiler. Page numbers below refer to the
reviewed reprint, pp. 252-259 (PDF pages 1-8); see the bibliographic note in
[documentation provenance](#design-notes-source).

| Design argument | Engineering consequence |
| --- | --- |
| A verifier should receive every permitted legality obligation that the compiler has not fully discharged (p. 254) | An observed runtime-check listing is not a complete legality export. Missing obligations must remain explicit, including when runtime checking is disabled. Legality assertions are limited to the conditions allowed by the Report. |
| Aliasing restrictions concern overlapping variables, components and collections (p. 255) | Preserve main-variable/containment reasoning across arrays, dereferences, imports and reference arguments. Distinct pointer variables alone do not establish distinct dynamic objects. |
| A discriminated constant remains safe after the original changes; a variable binding prevents changes that invalidate its selected type (p. 256) | Keep independent value snapshots separate from bound views and retain the latter's tag/lifetime protection, including through indirect accesses. |
| Binding requires the same type, while value transfer uses compatibility (p. 257) | Do not replace reference checks with assignment rules or equate types merely because their C layouts match. |
| Zones isolate raw storage management from typed object use (p. 256) | A zone allocates storage; the compiler still owns correct construction, initialization and typed access. |
| Machine-dependent modules contain machine dependencies without proving their implementations correct (p. 257) | Preserve the frozen machine profile and its explicit assumptions. Encapsulation is not evidence that a native representation or converter is safe. |

Two statements in the paper must not override the later Report. The paper
forbids importing variables into functions (p. 255); Report 11 explicitly
permits readonly imports and defines repeatability relative to unchanged
imported values. The paper describes exported types as belonging to the same
module instance (p. 257); Report 6.4 instead expands `x.T` by replacing the
module variable `x` with its type and comparing the remaining extended
parameters. Do not introduce unconditional physical-instance identity checks.
The paper also lists Real and I/O among omitted Pascal features (p. 253),
consistent with treating our Real and library interfaces as documented
extensions rather than finding new Report rules for them.

### Three categories of obligations

Keep unconditional static rules, optional language checks and mandatory
representation/resource operations distinct. `--no-checks` affects the
second category. It cannot erase export rights, an actual type argument,
required allocation size or an I/O status contract merely because the same
helper also emits a check.

Local `checked`/`not checked` clauses belong to the definition environment,
not the caller. Conditions omitted by policy introduce no extra evaluation,
side effects or condition-only captures. A normal flow guard is different:
`return(value) when condition` evaluates its Boolean condition even without
checks, and evaluates `value` only if the return occurs. Static result-type
errors remain errors even for a false guard.

Invariants, type preconditions and abstraction-related conditions have their
own attachment points. Runtime descriptor generation should not accidentally
execute a type condition while merely asking for its metadata. Readiness
must be propagated at the operation's scope through native scalars, sets,
pointers, described values, module components and aggregate clones.

A checked caller can still diagnose copying an incompletely initialized
module result returned from an unchecked definition. An unchecked read does
not set initialization flags. Unknown/invalid unchecked contents receive no
promised meaning.

### Verification annotations

An abstraction function before an invariant is source-level verification
commentary, not an executable routine. `ast_children` and `ast_child_slots`
still expose the complete source tree; `ast_compilation_children` omits the
annotation. The declaration pass marks it with `AST_FLAG_ANNOTATION` so
passes over separately allocated AST nodes also skip it. Prototype copies
can share that immutable source metadata. Do not instantiate its types,
resolve mathematical proof names into program imports, capture its inputs
or emit its body. The following invariant remains executable. An attempted
ordinary call to the annotation name receives a diagnostic without hiding
an actual language declaration of that name.

Manifest false type conditions remain static errors even without optional
checks. Dynamic type conditions execute at the genuine definition/application
point after actual inputs are bound; reusing a bound alias does not repeat
them. At `New`, fill genuinely open collection inputs and check their type
conditions before object construction. A forward type retains its original
condition before a completion's additional condition. Metadata queries must
not manufacture extra condition evaluations.

### Flow and finalization

Conditional `exit` and `return` lower through ordinary branch/scoped cleanup
machinery. A skipped return must not evaluate its value, create a temporary
pointer reference or exit a scope. A taken return releases the open local
scopes up to the current routine and joins its common result/postcondition
exit. A taken exit releases only through the nearest enclosing loop.
Module generators use the same cleanup, so no `Next` call follows an early
exit. Variant binding locks follow their own containing scope.

Branch reachability and short circuiting are not excuses to skip static
shape/type/rights checks that the language requires independently. For
runtime checks, preserve evaluation order, exact observation and original
source location rather than rebuilding a failing expression for printing.

### Legality model layers

The source includes more infrastructure than the public partial report
exposes. Keep their intended layers separate:

| Layer | Role |
| --- | --- |
| `legality.c` / `legality.h` | Typed shared expression/binding/event/obligation graph and JSON writing |
| `legality_program.c` | Retained source units, lexical scopes, symbols and syntax identities |
| `legality_evaluations.c` | Selected evaluation, snapshot and transition adapters |
| `cgen_observer.c` | Observations at existing generation/check sites |
| `legality_report.c` | Usable but deliberately partial JSON/text report |

Exact native integer values are serialized as exact decimal strings where
needed, not rounded through a floating JSON number. Source paths and bytes
have explicit encodings. Shared children are references, not recursively
expanded copies; a graph with thousands of shared levels must not become
exponential output. Stored-from links, event predecessors, source spans and
scope/activation identities carry meaning and must not be collapsed because
an AST pointer happens to be shared.

The historical independent JSON consumers checked those properties and
exercised small graph evaluators. Those Python readers have been removed.
The current `jq` consumer checks the public partial report's format and
coverage markers, unique IDs, references, source extents and original bytes,
including quoted/UTF-8 filenames and included units. Negative controls
verify rejection of corrupted reports. This does not restore the older
internal-model graph evaluators or establish complete verifier semantics;
a C producer cannot validate itself by asserting the same data it writes.

### Public partial report contract

`--list-legality` collects already prepared scalar range operands and local
Boolean guards. It internally emits into a discarded C stream to observe
existing checks; it neither invokes a C compiler nor runs the program.
Both JSON and readable text use the same collected data.

The JSON format is `euclid-legality-report`, version 1, with
`complete=false`. Coverage explicitly names missing areas. D03 identifies
assignment range checks and D21 case-label bounds where connected; other
callers can remain unclassified or have `rule=null`.

Bounds can be constants or symbolic bindings to already computed values.
They are not actual execution values and are not reevaluated source recipes.
Guards currently cover connected IF/ELSEIF and short-circuit observations;
ELSE/OR use the appropriate negative conditions. A true guard only means no
additional connected local guard is known. It is not a reachability proof.

Loops, case-arm predicates, prior assertions, call relationships, generated
contexts, initialization, pointer and overlap checks are not completely
modeled. Some check sites vanish statically or under local policy. An empty
report proves nothing about legality. Unsupported global/generated contexts
must stay explicitly unknown rather than acquire an invented guard.

Original lines are read from retained loader buffers, including includes,
not from re-opened files that may have changed. An approximate generated
location is marked as such. Internal C temporary numbers remain private
mapping keys. Format evolution and complete verifier work must preserve
these distinctions.

### Priorities for a complete legality export

The design rationale supplies a useful acceptance criterion: required
conditions that are not established statically must be accounted for, rather
than silently disappearing with a disabled runtime check. This is future
verifier work; the current version 1 report remains partial. It does not
require changing the frozen machine profile.

| Priority | Work | Acceptance evidence |
| --- | --- | --- |
| P0: obligation inventory and policy independence | Trace each Report-permitted legality obligation to its source, static discharge or residual condition. Record unsupported analysis explicitly. Collect obligations independently of optional runtime-check emission; keep host resource failures and implementation restrictions separate. | Checked and unchecked versions retain the same language obligations, or explicit evidence of static discharge. Suppressing a check does not silently remove the obligation or reevaluate its operands. Every inventory family has a witness. |
| P1: evaluation and control context | Connect definition environments, saved operands, routine activations, branch/case conditions, loops and exits. Identify the scope of assumptions from contracts and assertions; importing an assertion into a proof context requires an explicit justification. | Independent small-program oracles distinguish skipped branches, zero loop iterations, different activations and values captured before later mutation. Unknown reachability remains unknown. |
| P2: binding, type and lifetime conditions | Connect scalar/aggregate/module overlap and collection containment; extended-parameter equality; variant binding/tag protection; initialization; and pointer/collection operations. Reuse saved semantic contexts and evaluation events. | Cover same/different dynamic objects, independent collections, equal/unequal nonmanifest type arguments, snapshot versus bound variants, and reads before initialization. No invented native address or refreshed source recipe stands in for a stored value. |
| P3: independent semantic validation and completeness claims | Extend the Python-free consumer beyond structural JSON validation with bounded semantic oracles. Review format/version changes explicitly and maintain the readable report from the same model. | Negative controls detect incorrect conditions, guards, signedness, activation links and snapshots, not only missing IDs or malformed bytes. Completeness requires an accounted-for obligation inventory and stated analysis boundary; an empty report or passing schema check is insufficient. |

P0 is the first implementation step. P1 provides context needed by much of
P2; a few local P2 families can be connected earlier if their limits remain
explicit. Structural and semantic consumer checks should grow with each
stage, rather than waiting until P3. No stage changes `complete=false` merely
because its own subset passes. Keep existing JSON version 1 behavior stable
until a separately reviewed format transition is necessary.

## Traversal and resource limits

Several historical notes describe limits that were subsequently removed.
The following sequence records the enduring design, not current open bugs:

| Work area | Current implementation rule |
| --- | --- |
| Expanded module values, D-577 | Explicit field/namespace/receiver frames replace the former 128-level compiler checks |
| Member/type views, D-578 | Explicit worklists replace the former 256/512-level semantic budgets |
| Binding/export navigation, D-579 | Explicit traversal with policy and owner context retained |
| Variant/type comparisons, D-580 | Pair worklists and marker-aware memoization replace fixed recursion budgets |
| Classification, measures, fixed-address proof, D-581 | Separate frames retain order, known/unknown results and active-cycle distinction |
| Bound recipes and dependency searches, D-582 | Stable recipe indices and explicit continuations replace source-depth budgets |
| Parser and AST events, D-583 | Dynamic continuation/event frames replace the fixed parser/AST 256-depth budget |

Do not restore source-dependent C recursion as a cosmetic simplification.
Do not simply raise a constant or rename an internal construct count as an
`end` nesting limit. Host memory, representable sizes and the external C
compiler still impose real constraints, but they are different from an
arbitrary logical source-depth budget.

### Worklist and memoization invariants

- Preserve the prior child and field order where it affects evaluation,
  diagnostics, recipe numbering, initialization or emitted loops.
- Separate active ancestors from completed shared DAG nodes.
- Keep stable indices or separately allocated nodes across `realloc`.
  Never retain pointers into a growable recipe/frame array across a child
  traversal that can grow it.
- A previously saved value wins before further recipe substitution.
- Recipe memoization keys include node, input group, storage need,
  evaluation mode, observation and callee mode. Different observation
  sites are not one reusable evaluation.
- Caches computed before bindings finish must be request-local or otherwise
  invalidated by the relevant semantic changes.
- Memory exhaustion is an error with a useful source site; it is not type
  inequality or silent absence of a field.

A small bounded inlining/optimization probe that conservatively falls back
is not a language rejection budget. Keep that distinction when auditing
remaining numeric constants.

### Remaining runtime guards

Runtime storage-measure traversal, external aggregate type construction and
external binding-target search retain explicit 128-level guards in the
runtime headers. They protect particular runtime/external representation
paths. They are not an excuse to reject all ordinary source type graphs
at that depth or to claim all runtime structures are unbounded.

Mandatory arithmetic checks include byte/bit extents, allocation sizes,
strides and alignment. Keep known zero-sized values, unknown measures,
layout cycles, overflow and allocation failure distinguishable. Runtime
checks disabled by user policy do not authorize wrapping an allocation
size or guessing a missing representation.

## Tests and evidence

### Maintained stages

The maintained tests use Make, the POSIX C runner and declarative data.
They require no Python or network access. The fast suite is a subset of the
regular suite. Stress and sanitizer runs have different contracts and are
not implied by a fast package check.

| Command | Scope |
| --- | --- |
| `make check-build` | Prepare the compiler, runner, probe and fast C programs |
| `make check` | Fast package cases plus runner self-tests |
| `make test-build` | Prepare every regular direct C program |
| `make test` | All regular cases, including the fast subset |
| `make test-stress` | Additional deep module/ownership programs |
| `make test-sanitize CC=/usr/bin/clang` | Instrument the compiler, generated Euclid programs and direct runtime tests |
| `make test-sanitize-runtime CC=/usr/bin/clang` | Run the direct runtime cases with ASan/UBSan only |
| `make test-list` | List regular case identities without running them |
| `make -C emacs test` | Strict byte compilation and ERT editor tests |

Current case counts come from `tests/cases/index.tsv`, not from a separately
maintained total in a historical report. The initial maintained selection
had 427 regular cases and seven additional stress cases. Eleven basic Real
cases and eight user examples extend the regular selection. Direct C test
programs can perform many internal assertions; the runner counts one
invocation, not each assertion, as a case. Do not compare that count directly
with an older Python catalogue's generated combinations.

Measured baseline runs during migration were 20 fast cases in about 2.4
seconds, 427 regular cases in about 65 seconds, seven stress cases in about
50 seconds, eleven added Real cases in about 2.9 seconds and eight examples
in about 2.1 seconds. A compiler/generated-program sanitizer run including
the Real additions passed 238 cases in about 106 seconds. Build time and the
roughly one-second runner self-test are separate. These timings are
observations on the development host, not portable performance guarantees.

A fast run also passed with a PATH containing no Python executable.
`make clean` was checked after actual builds: generated files disappeared
and source/evidence file hashes were unchanged. Repeat that check when
moving output locations or adding a new build system.

### Design Notes test-gap review

Review baseline: commit `be568f7`, inspected on 2026-12-15. Evidence below
comes from the maintained `tests/cases/index.tsv`, its invoked C programs and
the report-reference harness. Unscheduled source fixtures and historical
catalogues do not count as current end-to-end execution coverage. This
review identifies evidence gaps, not newly demonstrated compiler defects.

| Combination suggested by the paper | Current evidence | Remaining focused work |
| --- | --- | --- |
| Equal/different dynamic array indices and static aliases | Maintained `sp4-import-pairs-*` and `sp4-export-pairs-*` cases exercise checked and unchecked policy; module scalar/element aliases also have static rejection witnesses. | Reuse these cases; another Cartesian product of access modes is unnecessary. An unchecked invalid execution is a policy control, not proof of legal semantics. |
| A collection or owning module together with its dynamic object | `tests/names.c` covers same/different owners, variable/readonly references and independent value arguments. The report harness checks collection-containment diagnostics. | These are semantic/diagnostic checks. Retain that distinction from allocation, generated calls and runtime alias handling. |
| Runtime variant snapshots and tag protection | Maintained `variant_runtime-01` tests copying and views; `variant_runtime-05` rejects changing a bound tag. Existing converter programs execute a bound variant view. | Direct runtime evidence does not establish the complete lowering of a discriminating constant or an indirect bound-variable access. |
| A discriminating constant after the original changes variant | Parsing, name binding, ordinary module snapshots and runtime record copies have separate witnesses. No maintained executed source witness for this exact combination was identified. | Add one source-level snapshot/retagging program with assertions on the saved fields and the original's new variant. |
| A bound variant accessed indirectly while its tag is protected | The direct runtime bound-tag failure is maintained; generic binding rights also have witnesses. | Add one source-level indirect-access pair: a permitted update that preserves the selected type, and an attempted retag rejected statically or dynamically as appropriate. |
| Two dereferenced pointers that may denote the same object | Collection ownership and reference lifetime have semantic/runtime tests, but no maintained generated-call witness for this exact equal/unequal object pair was identified. | Add a compact checked-call fixture covering distinct allocated objects and a copied pointer to the same object, with a control that passes pointer variables without confusing them with their targets. |

The proposed additions are three focused source-level test families, not a
new generated test catalogue. Include a legal success control with each
failure, inspect source and generated behavior together, and reuse existing
fixtures where possible. Do not duplicate their component-level tests or
claim a newly discovered implementation bug from the absence of a test.

### Case format and runner behavior

The index is TSV with ten nonempty fields:

```text
tier  group  id  action  source  arguments  status  stdout  stderr  stdin
```

Use actual tabs. Tiers are `quick`, `regular` and `stress`; selecting regular
also selects quick. Groups name behavior areas, not implementation phases.
IDs should be unique within their group. The existing migration provenance
records old backend names and indices; they are historical origin keys,
not a dependency on a generator still being present.

Actions are:

- `run`: compile an executable successfully, then check its execution.
- `reject`: request C generation and expect a static rejection; no output
  file may be produced.
- `compiler`: run a compiler mode directly and compare its output/status.
- `exec`: invoke a direct C test from the project working directory.
- `unit`: invoke a direct C test with `tests/` as its working directory.

Arguments are separated by `|` and passed as an argument vector without
shell evaluation. `@work@/name` selects a private test file. `-` means empty
input/output, `*` deliberately ignores output, a filename selects byte-exact
comparison, and `~filename` checks that diagnostic text is present. Inputs
are files, retaining UTF-8 and embedded null bytes exactly.

Work directories live below `build/test-work/`. Success removes the private
files; failure preserves source, outputs and generated program for diagnosis.
The default limit is 30 seconds per subprocess; stress uses 300. The runner
creates a process group and terminates the group on timeout. A signal cannot
be accepted as an expected ordinary language error. Sanitizer diagnostics
fail even when a nonzero program status was expected.

The runner's eight self-tests establish successful exact output and expected
error handling, and reject wrong output, wrong status, sanitizer messages,
signals, timeouts and malformed case data. Keep those independent failure
probes when changing the runner; a suite that merely counts successful
process exits can silently lose its ability to detect failures.

### What is retained and what was retired

The curated backend cases retain explicit feature families with separate
success, static-error and runtime-error outcomes, paired checking modes
where relevant, and recent context regressions. The 182 direct runtime
contracts were captured only after their original Python assertions had
passed. Their expected output/status now lives as data. The Real fixture
map similarly preserves basic results while avoiding the full old matrix.

All 36 Python files and the legacy Makefiles were removed. This intentionally
does not preserve every old generated cross-product or auxiliary check.
The gaps include additional generated-C structure/ABI assertions, internal
JSON graph evaluators, extensive driver fault injection and exact position
matrices, extended Real/file-I/O matrices, the read-only-output flush-error
probe, and compiler-API/allocation-failure sanitizer coverage. The public
partial JSON report now has an independent `jq` consumer. Driver regressions
cover same-file/hard-link protection, failed output publication, missing or
failing C compilers, signals, preservation of previous output and staging
cleanup. These are selected boundary contracts, not exhaustive fault injection.

The compiler/generated-program sanitizer pass skips direct unit/runtime
executable rows. A separate runtime pass recompiles the twelve checked and
unchecked runtime binaries with ASan/UBSan and runs all 182 runtime rows
against the same expected data. `make test-sanitize` runs both passes;
`make test-sanitize-runtime` runs just the latter. Instrumented binaries live
in `build/tests/sanitize/`, leaving normal test binaries unchanged. Neither
pass claims that the remaining compiler-API unit binaries are instrumented.

The associated C sources and Euclid fixtures are retained where useful.
Their mere presence does not mean they are selected by the maintained index.
`tests/cases/migration.json` records the retired files, provenance and scope.
Use a concrete missing contract to justify adding a case; do not restore
thousands of combinations merely to recover an old percentage.

### Important direct regressions

- `result_interface.c`: hidden-channel ordering across the three ABI forms.
- `cgen_resources.c`: seven temporary-file failures, stream errors and state
  restoration; the full program performs 176 checks.
- `module_contexts.c`: saved/selected context handling.
- `resource_limits.c`: direct graph/limit behavior distinct from parser depth.
- Runtime C tests: checked and unchecked ownership, initialization, machine
  representations, external bindings, stream/status contracts and variants.
- `tests/analysis/collection-state-direct.euc` and
  `collection-state-variant.euc`: both must reject nonassignable collection
  state statically, including with checks disabled.
- `tests/analysis/module-record-condition-deferral.euc`: semantic convergence
  through saved record inputs; it must not loop on discarded projections.
- `tests/analysis/collection-transfer-order.c`: the normal guarded path
  succeeds; `--unguarded` intentionally demonstrates the former unsafe
  transfer order under ASan. That negative diagnostic mode is not a normal
  passing suite case or proof of a complete Euclid path to the old branch.

### Historical verification is not current coverage

D-671 closed seven documented work blocks with staged accepted evidence for
38,329 catalogue identities. Historical coverage was accepted explicitly;
older successful groups were not relabeled as fresh executions with every
later compiler. D-668 included 1,370 fresh final cases normally and the same
1,370 with compiler/generated-C sanitizers. All 23 final finding identities
and 172 ABI original cases were included. The last complete emission scan
was D-646, not every later revision.

D-669 mapped all 86 manual-matrix rows, including 64 historical B/O/MI
markers, to later findings and a 71-family legality index. D-670 linked 403
fixture reviews, kept 393 invalid originals as rejections, and retained
expectation provenance. The older 22/86 matrix counter was not reinterpreted
as a new pass percentage. The missing original D-560 list of 98 machine
fixtures remains an archival gap.

These are historical facts, not a claim that the current smaller suite
proves the same set of properties. Nor do they prove unrestricted language
conformance, unbounded resources or a complete verifier export. Later source
review and test cleanup are distinct from that phase closure.

To inspect the last committed old tools and reports, use Git revision
`7502b29`; the original phase closure belongs to `ca071bb`. Restore the whole
appropriate tree when repeating a hash-bound historical check, not just
its deleted script. The current source and documentation have intentionally
changed, so historical hashes must not be rewritten to make a current
checkout appear to be the old evidence snapshot.

## Installation and RPM maintenance

### Development versus installed compiler

The ordinary development compiler records the source runtime directory.
Installation uses a separately compiled `driver-install.o`, with the target
runtime directory below `DATADIR/euclid/runtime`. Other compiler objects
are reused. The recorded path excludes `DESTDIR`, which is only a staging
prefix. A small content-compared stamp ensures changing the target prefix
rebuilds this driver without treating every unchanged installation as a
new compiler source build.

`install-build` prepares the installed executable, allowing RPM compilation
to happen in `%build`. `install` stages it, the thirteen runtime headers,
manuals, examples, license and manpages. `install-emacs` is separate so a
plain compiler installation does not require Emacs. The manpage's `euclidc`
name is an alias of the requested `euclid` page.

Do not accidentally install the development compiler: its absolute source
header path will disappear after a package build directory is removed.
Verify the installed variant by compiling a nontrivial program with only
its installed runtime-header closure available.

### RPM policy and layout

`rpm/euclid.spec` uses SPDX `GPL-3.0-or-later`, Fedora build flags, explicit
build dependencies, `%autosetup`, Make build/install macros, a real `%check`
phase, documentation/license file flags and an optional noarch Emacs
subpackage. It does not add an invented upstream URL. Supply a real URL
and downloadable source location if the project acquires one.

The main package contains the compiler and runtime headers because both are
needed to compile programs. There is no shared library, devel split or
ldconfig scriptlet. It requires a system C compiler. The editor package
requires the compiler and the appropriate Emacs capability/filesystem;
its bytecode compatibility follows the builder's Emacs version.

The local packaging helper archives the current working tree rather than
silently dropping uncommitted source files through `git archive`. It selects
only the build/test/editor/examples/RPM sources and maintained original
manuals. The report scan/transcription and bulky historical evidence are
excluded from that source archive. This is a deliberate licensing and
maintenance boundary, not a claim that the historical report is GPL.

Default packaging artifacts are under `build/rpm/`, so root `make clean`
removes them. A custom TOPDIR should be outside the archived source
directories; its lifecycle belongs to its caller. Source archive ownership,
ordering and timestamp are normalized, using the last commit timestamp as
the default SOURCE_DATE_EPOCH. Update root VERSION and SPEC Version together.

Useful commands:

```sh
make -C rpm check
make -C rpm source
make -C rpm srpm
make -C rpm rpm
make -C rpm RPMFLAGS='--without emacs'
```

These are local build rules, not an automatic publication or package signing
service. No network or privileged installation is part of them. Review the
[Fedora spec style guide](https://fedoraproject.org/wiki/SpecStyleGuide),
[license packaging guidance](https://fedoraproject.org/wiki/Packaging/LicensingGuidelines)
and [Emacs packaging guidance](https://fedoraproject.org/wiki/Packaging/Emacs)
when changing the distribution layout.

## Editor and examples

`euclid-mode.el` is a standalone major mode. Its syntax table, character
literal propertization and case-sensitive font locking must agree that
comments do not nest and that a character literal such as `$$'`, `${` or
`$(` does not open an unrelated string/comment/parenthesis.

Named `end` clauses use the declaration's type or routine face. The matcher
ignores strings/comments and permits a comment between `end` and its name.
Structural closing keywords keep keyword faces; Boolean/case closing labels
remain constants. This is editor highlighting, not complete semantic name
resolution. Keep its search bounded by font-lock's limit and preserve match
data when looking up a declaration.

The indentation scanner has explicit immutable frames and a forward
checkpoint. Buffer changes before that checkpoint, a changed indent offset
or a narrowed buffer invalidate the cached state. Repeated region indentation
should be linear rather than rescanning the whole prefix on every line.
String contents are not reformatted. The default four-space convention is
the user's Fibonacci layout: nested imports under the declaration/action,
aligned `begin`, indented body, aligned named end.

The ERT suite covers activation, quoting, literal/comment syntax, indentation,
record alternatives, parentheses, forward declarations, cache invalidation,
navigation, compiler argument quoting, named-end faces and that Fibonacci
layout. Byte compilation treats warnings as errors. `euclid-init.el` is a
small distribution startup file; its load-path addition is relative to the
installed site-start directory, not a developer's home directory.

Examples are ordinary source programs, not hidden runtime fixtures. Keep
short entry examples as well as realistic combinations: parameterized
records and snapshots, multiword sets, counted acyclic lists, status-based
files, explicit Real conversion and separate module sources. The Fibonacci
example uses an iterative implementation so its demonstration at 42 does
not take exponential time. The original recursive layout remains an editor
regression, not a performance benchmark.

Example outputs are declared in the normal C-runner index. The file example
creates `euclid-example.bin`; the runner contains that effect in its private
directory. The module example needs an explicit include path when invoked
from the repository root. Install its supporting module source alongside
its application, not just top-level `.euc` files.

## Changing the compiler

### Choose the owning abstraction

Before adding another branch, identify the existing shared operation:
source type navigation, concrete definition binding, value place preparation,
argument/result classification, module traversal, descriptor operation or
reference transaction. Moving repeated code into a helper is useful only
if its semantic inputs and lifetime are explicit.

A new expression form normally requires token/parser/event/AST handling,
semantic domain/access checking, constant/manifest classification where
applicable, backend evaluation and source diagnostics. A new storable type
also needs initialization, readiness, assignment, comparison, literal and
reference behavior; arrays, records, modules, results, captures and
collections can expose missing integration.

A new runtime helper should retain the language operation's original site
for diagnostics. It must not silently choose a new global/local checking
policy, drop a saved owner or reinterpret public type identity as private
payload layout.

### Preserve evaluation and lifetime

For every stored type, expression or argument, ask where it is evaluated,
which activation owns the result, which later operations reuse it and when
its last logical owner disappears. Test mutation of the original variable
after definition, repeated execution of the same local declaration, empty
arrays, aliases and a returned/captured context. Those are stronger checks
than repeating a constant literal through many syntax variants.

For references, compare logical counts before and after the whole transfer,
not an incidental intermediate retain. Distinguish a borrowed view from
another owning value. Exercise a transfer that removes the last source
reference while subsequent checks still need its type data.

For error handling, fail a real allocation/temporary stream or output
operation and inspect restored state. Do not make a test that merely repeats
the implementation's branch table. For ABI work, verify order and actual
execution as well as names in emitted text.

### Regression strategy

Start with the smallest independent counterexample. Establish whether it
fails on the previous compiler, on new code, or only because the fixture
violates an already confirmed language rule. Do not repair an invalid
fixture by weakening readonly, import, type or machine-profile rules.
If an expectation changes, explain the language basis and preserve its
provenance.

Run the focused group and relevant direct C checks, then the regular suite.
Use compiler and generated-program sanitizers for ownership/representation
work. Add stress only where source/graph depth or workload is involved.
A syntax-only success does not establish initialized execution; a successful
`--emit-c` does not establish that C compiles or the program behaves correctly.

During backend refactoring, a compiler built before the change can still
serve as a byte/diagnostic reference, but the old Python comparison tool is
not installed in this tree. Reintroducing a maintained comparison facility
should use the current declarative inputs and explicit output contracts,
not restore an implicit second catalogue.

### Review closure and remaining engineering choices

The recorded source review closed R01–R06 in its stated scope: unused
entries, duplicated array preflight, expression/call state handling, shared
capture preparation, common hidden-result ABI and the literal lifetime
fault. Follow-up work repaired temporary-stream state restoration and split
type generation by responsibility. It was not an exhaustive proof that no
other duplication or bug remains.

Avoid optimizing lookup tables or inventing a new runtime framework merely
because a source file is long. Measure actual workloads first. The retained
benchmarks under `tests/benchmarks/` separate aggregate values, module
contexts and recursion. Compare optimization and checks deliberately;
profiling is opt-in and should not create timing-dependent correctness
thresholds. The old Python/gprof wrapper is retired, but native tools can
measure those programs directly.

## Remaining work and decisions

The following work is open or deliberately deferred. Closed historical
intermediate findings must not be reintroduced as if they were still the
current todo list.

| Area | Required future work |
| --- | --- |
| Diagnostic Report references | The [803-call-site review](#diagnostic-reference-review) is complete; review new/changed diagnostic paths against both Report forms and keep conditional mappings and exclusions explicit |
| Complete verifier export | Follow the [P0-P3 priorities](#priorities-for-a-complete-legality-export), starting with an obligation inventory independent of optional runtime policy; retain explicit partial coverage until semantic validation justifies a completeness claim |
| General machine expansion | A concrete new use case and scope decision are required; arbitrary foreign objects, overlapping views and missing context reconstruction remain outside the frozen profile |
| Separate compilation | Design persisted interfaces, opaque identities, prototype inputs, rights, dependencies and a versioned common ABI; splitting generated C is not sufficient |
| General FFI | Define type mapping, calls, strings/pointers, ownership and errors first; callbacks and other languages need their own scope |
| Smaller subrange storage | Measure real workloads; preserve native arithmetic, alignment, references, captures, C interfaces and range checks when considering compact arrays |
| Source formatter and warnings | Separate tooling decisions; no existing generic formatter or automatic import-warning policy is implied |
| Retired unique test contracts | Extend internal JSON graph evaluation, exact driver positions/fault injection, extra ABI assertions and compiler-API sanitizer coverage where they protect future changes |
| Performance | Measure linear lookup and repeated metadata work before adding caches or replacing algorithms |

A complete visual report transcription review is **finished**, not a
remaining task copied from an earlier phase-closure page. A limited machine
profile and the partial verifier report are intentional current boundaries,
not authorization to silently broaden either one.

### Selected enduring decisions

| Original decision | Preserved meaning |
| --- | --- |
| D-001/D-025/D-037 | Mathematical Integer is distinct from native storage/evaluation carriers |
| D-002/D-008/D-032/D-033 | Explicit lexical profile, optional grammar semicolons, Unicode characters and length-bearing strings |
| D-022/D-023/D-592 | Whole-program semantic includes, canonical unit identity and explicit working-directory/-I search |
| D-024/D-026/D-410 | Free-variable and manifestness rules are semantic contracts, not optimization decisions |
| D-080/D-090–D-095 | Shared value places, structural comparison, captures, result interfaces and explicit cleanup/state |
| D-098/D-512/D-531 | Machine field representation and payload measures remain distinct from compiler frames |
| D-100/D-110 | Startup is an ordinary implicit module instance |
| D-108/D-389/D-542 | Optional checks do not weaken static access/readonly rules; import/export list checks are distinct |
| D-127/D-128 | Local opaque identity follows declaration execution and the declaring context |
| D-229/D-230 | Shared definition/view preparation and actual native routine entries |
| D-231–D-249 | Sets, collections and shared saved bindings use common value/ownership operations |
| D-411 | Guarded return/exit uses normal conditional control flow and cleanup |
| D-503/D-504 | Machine interface is frozen at a limited supported profile |
| D-507/D-591 | IO and optional binary64 Real are explicit library/language extensions |
| D-577–D-583 | Replace source-depth budgets with correct iterative traversal, not larger constants |
| D-584–D-590 | Separate obligation inventory, typed model, source/evaluation observations and partial usable report |
| D-611 | Native integer transport and the report's extended-operand guarantee are different questions |
| D-668–D-671 | Staged historical evidence and its limits are not a fresh universal coverage claim |

The complete decision history remains in Git. This table is an index of
architectural constraints, not a replacement assertion that every old
implementation stage or test count is still current.

## Documentation provenance and historical evidence

### Which material is authoritative now

The maintained entry points are root `README.md`, `MANUAL.md`, this guide
and `euclid.1`. Earlier Markdown design/audit/plan files have been consolidated
rather than left as competing current specifications. Historical prose often
starts with an original failure, proposal or open task and records its repair
later. Carrying only its first status paragraph forward would restore already
removed limits or already repaired defects.

The source tree remains authoritative for concrete C interfaces. The report
remains authoritative for the historical language text; current extensions
and deliberate interpretations are distinguished in the user manual. Source
comments and small test reproducers supplement this guide, not a missing
private notebook or an old absolute path under a developer's home directory.

The 38 retired JSON files (historical evidence, inventories, fixture reviews,
OCR progress and the handwritten legality-export design example) are
recoverable from Git, together with earlier design, audit and migration
history. They are not dependencies of the maintained build or tests. The
only retained JSON file is `tests/cases/migration.json`, which records the
current test selection's provenance and migration limits. The compiler's
JSON legality-report output is independent of these repository files.
Retained raw source material may still name historical tools or documents;
those names identify their original snapshot. No historical expected hash
has been rewritten to certify the reorganized tree as an old snapshot.

### Design Notes source

G. J. Popek, J. J. Horning, B. W. Lampson, J. G. Mitchell and R. L. London,
*Notes on the Design of Euclid*, ACM SIGPLAN Notices 12(3), 1977, pp. 11-19.
The separately supplied scan `Notes_on_the_design_of_Euclid.pdf` is an
eight-page reprint numbered 252-259. All eight pages were visually reviewed;
temporary OCR aided searching but did not replace the scan. The paper is not
bundled into the repository or needed by the build.

Use it for the design motivations summarized under
[checking policy](#design-rationale-and-source-precedence). The later
[1981 Report](Report_on_the_programming_language_EUCLID.md), the documented
compiler profile and the implementation/tests remain distinct sources of
authority. In particular, retain the later readonly-function-import and
expanded-type-identity rules rather than restoring the earlier wording.

### Report preservation and OCR decisions

Keep both the original PDF and the reviewed Markdown. Markdown is useful
for navigation and search; the scan permits checking typography, formulas
and unresolved printed anomalies. Only retaining Markdown would require a
new assurance about its independence from the scan; that reduction is not
being made.

The completed editorial pass visually reviewed all 90 physical PDF pages,
including wrapper, cover and blank pages. Earlier partial sample reviews
are not counted again as completed pages. The transcription preserves
confirmed printed anomalies separately from OCR corrections and implementation
interpretations. The external ResearchGate wrapper is not treated as report
body text. The compiler, tests and machine profile were not changed by that
editorial pass.

| File | SHA-256 at completion of the visual review |
| --- | --- |
| `Report_on_the_programming_language_EUCLID.pdf` | `a68d57f228514a3ca6a84dc6e544a266f40c7826ef28d4023df9f08085e00c04` |
| `Report_on_the_programming_language_EUCLID.md` | `d2353b1e567f62d9d334a9c15272ba5b24e4a3a85f8c74522b68b69ab12704ea` |

These hashes identify the completed visual-review snapshot. Later editorial
introduction/link cleanup leaves the transcribed report body unchanged.
The report is excluded from the project's GPL licensing grant
and from the locally produced RPM sources/packages. Do not add GPL headers
to it, silently correct its semantics or regenerate its PDF as if that were
the historical scan.

### Preserved printed anomalies

PDF page numbers below are physical pages; printed numbers can differ.
The thirteen cases remain transcription notes, not new compiler rules.

| ID | PDF page(s) | Preserved observation |
| --- | --- | --- |
| Q01 | 16 | IBM PL/I identifier example has an unclear/missing break glyph and the printed word `sing`; no guessed underscore is inserted. The Teletype variant remains separate. |
| Q02 | 23 | The printed Boolean definition separates false and true with a semicolon, although the enumeration production uses commas. |
| Q03 | 31 | The machine-record size formula has an unmatched outer parenthesis and its printed boundary-byte issue; neither is silently repaired in the transcription. |
| Q04 | 40 | A variable list repeats `real2` rather than being normalized to two distinct names. |
| Q05 | 52, 56–57 | Binding examples omit `var` despite later assignments; the missing qualifier is not invented. |
| Q06 | 60 | Replace has the printed length precondition and a `tgt`/`target` name inconsistency. |
| Q07 | 54–55 | Case/for productions contain semicolons not consistently repeated in examples; both are preserved as printed. |
| Q08 | 61–62 | Recursion prose contains its printed wording anomaly; Catenate's condition/result-length and mismatched assertion delimiters are not algorithmically repaired. |
| Q09 | 63 | CyclicScan.Next uses the printed inequality in its stop assignment; the enumeration commas are restored from the scan. |
| Q10 | 77 | The appendix's block production uses one colon; it does not introduce a new assignment syntax. The empty standard-type subsection on PDF 74 is genuinely empty. |
| Q11 | 80 | The Toronto manifest-if discussion prints false for both omission cases; one occurrence is not guessed into true. |
| Q12 | 82–83 | An extra apostrophe and differing char/Char capitalization remain as printed. |
| Q13 | 84–88 | Duplicate index entries, repeated page numbers, unusual ordering and capitalization are retained rather than normalized as language identifiers. |

The separate extracted grammar corrected clear OCR/nonterminal linkage
mistakes, treated `all` as a terminal after checking the bold scan, preserved
optional grammar separators and distinguished syntax from semantic rules
such as the minimum enumeration size. Such corrections do not authorize
changing the report copies or interpreting every old example as a valid
current executable program.
