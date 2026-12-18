#!/bin/sh
# Witnesses for the reviewed mappings; do not infer rules from error wording.
set -eu
compiler=${1:-build/euclidc}
work=$(mktemp -d build/report-references-XXXXXX)
trap 'rm -rf "$work"' EXIT HUP INT TERM
check_reference() {
    section=$1 expected_message=$2
    cat > "$work/source.euc"
    result=0
    "$compiler" --emit-c "$work/source.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
    test "$result" -eq 1
    test ! -s "$work/out"
    test ! -e "$work/output.c"
    grep -F "$expected_message" "$work/err" | grep -F "[Report $section]" > /dev/null
    if grep ': note:' "$work/err" | grep -F '[Report '; then exit 1; fi
}
check_reference 6.2.3.2 'module state requires a module instance' <<'EOF'
type Main = module
    type Counter = module exports(Advance)
        var value: SignedInt := 0
        procedure Advance = imports(var value) begin value := value + 1 end Advance
    end Counter
    initially imports(Counter) begin Counter.Advance end start
end Main
EOF
check_reference 6.2.3.2 'module state requires a module instance' <<'EOF'
type Main = module
    type Counter = module exports(Read)
        var value: SignedInt := 0
        function Read(seed: Integer) returns result: SignedInt = imports(value) begin return(value) end Read
    end Counter
    type Alias = Counter
    initially imports(Alias) begin const invalid := Alias.Read(0) end start
end Main
EOF
check_reference 6.2.3.2 'module state requires a module instance' <<'EOF'
type Main = module
    type Counter = module exports(Read)
        var value: SignedInt := 0
        function Read returns result: SignedInt = imports(value) begin return(value) end Read
    end Counter
    type Alias = Counter
    initially imports(Alias) begin const invalid := Alias.Read end start
end Main
EOF
check_reference 6.4 'module array constant requires module elements' <<'EOF'
type Main = module
    type Cell = module exports(:=) var number: SignedInt end Cell
    const source: array 1..1 of SignedInt := (1)
    const invalid: array 1..1 of Cell := source
end Main
EOF
cat > "$work/module-state.euc" <<'EOF'
type Main = module
    type Counter = module exports(:=, Advance, Read, Idle)
        var value: SignedInt := 0
        procedure Advance = imports(var value) begin value := value + 1 end Advance
        function Read returns result: SignedInt = imports(value) begin return(value) end Read
        procedure Idle = begin end Idle
    end Counter
    initially imports(Counter) begin
        var current: Counter
        Counter.Idle
        current.Advance
        begin const saved := current assert(saved.Read = 1) end
    end start
end Main
EOF
"$compiler" --emit-c "$work/module-state.euc" -o "$work/module-state.c" > "$work/out" 2> "$work/err"
test -s "$work/module-state.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_reference 9.1.2 "routine 'Action' expects 1 argument, found 2" <<'EOF'
type Main = module
    procedure Action(seed: Integer) = begin end Action
    initially imports(Action) begin Action(1,2) end start
end Main
EOF
check_reference 8.2 "routine 'Identity' expects 1 argument, found 2" <<'EOF'
type Main = module
    function Identity(seed: Integer) returns result: SignedInt = begin return(seed) end Identity
    initially imports(Identity) begin const invalid := Identity(1,2) end start
end Main
EOF
check_reference 7 'initializer requires a value; this routine has no result' <<'EOF'
type Main = module
    procedure Action(seed: Integer) = begin end Action
    initially imports(Action) begin const invalid := Action(1) end start
end Main
EOF
check_reference 7 'initializer requires a value; this routine has no result' <<'EOF'
type Main = module
    function Action(seed: Integer) = begin end Action
    initially imports(Action) begin const invalid := Action(1) end start
end Main
EOF
check_reference 7.4 'reference parameter requires identical scalar types, including subrange bounds' <<'EOF'
type Main = module
    procedure Touch(var item: 1..3) = begin end Touch
    initially imports(Touch) begin var original: 1..4 := 1 Touch(original) end start
end Main
EOF
check_reference 7.2.1 'array access requires exactly one index' <<'EOF'
type Main = module
    procedure Touch(var item: SignedInt) = begin end Touch
    initially imports(Touch) begin var items: array 1..2 of SignedInt Touch(items(1,2)) end start
end Main
EOF
check_reference 11 'function result type containing final actions is not assignable' <<'EOF'
type Main = module
    type Resource = module finally begin end finish end Resource
    function Create returns result: array 1..1 of Resource = begin end Create
end Main
EOF
check_reference 6.2.4 'machine-dependent record must not define a prototype' <<'EOF'
type Main = machine dependent module
    type Raw = machine dependent record var number(at 0): SignedInt end Raw
    type Alias(n: Integer) = Raw
end Main
EOF
check_reference 6.4 'module assignment requires the same opaque module type' <<'EOF'
type Main = module
    type First = module exports(:=,=) var number: SignedInt end First
    type Second = module exports(:=,=) var number: SignedInt end Second
    initially imports(First,Second) begin var a: First var b: Second a := b end start
end Main
EOF
check_reference 6.4 'module comparison requires the same opaque module type' <<'EOF'
type Main = module
    type First = module exports(:=,=) var number: SignedInt end First
    type Second = module exports(:=,=) var number: SignedInt end Second
    initially imports(First,Second) begin var a: First var b: Second const invalid := a = b end start
end Main
EOF
check_reference 6.4 'module assignment requires matching prototype arguments' <<'EOF'
type Main = module
    type Box(n: Integer) = module exports(:=,=) var number: SignedInt := n end Box
    initially imports(Box) begin var a: Box(1) var b: Box(2) a := b end start
end Main
EOF
check_reference 6.4 'module comparison requires matching prototype arguments' <<'EOF'
type Main = module
    type Box(n: Integer) = module exports(:=,=) var number: SignedInt := n end Box
    initially imports(Box) begin var a: Box(1) var b: Box(2) const invalid := a = b end start
end Main
EOF
check_reference 6.4 'module constant requires matching prototype arguments' <<'EOF'
type Main = module
    type Box(n: Integer) = module exports(:=,=) var number: SignedInt := n end Box
    initially imports(Box) begin var actual: Box(2) const invalid: Box(1) := actual end start
end Main
EOF
check_reference 6.4 'module value parameter requires the same module type' <<'EOF'
type Main = module
    type First = module exports(:=,=) var number: SignedInt end First
    type Second = module exports(:=,=) var number: SignedInt end Second
    procedure Accept(item: First) = begin end Accept
    initially imports(Second,Accept) begin var actual: Second Accept(actual) end start
end Main
EOF
check_reference 6.4 'module reference parameter requires the same module type' <<'EOF'
type Main = module
    type First = module exports(:=,=) var number: SignedInt end First
    type Second = module exports(:=,=) var number: SignedInt end Second
    procedure Accept(var item: First) = begin end Accept
    initially imports(Second,Accept) begin var actual: Second Accept(actual) end start
end Main
EOF
check_reference 6.4 'module value parameter requires matching prototype arguments' <<'EOF'
type Main = module
    type Box(n: Integer) = module exports(:=,=) var number: SignedInt := n end Box
    procedure Accept(item: Box(1)) = begin end Accept
    initially imports(Box,Accept) begin var actual: Box(2) Accept(actual) end start
end Main
EOF
check_reference 6.4 'module reference parameter requires matching prototype arguments' <<'EOF'
type Main = module
    type Box(n: Integer) = module exports(:=,=) var number: SignedInt := n end Box
    procedure Accept(var item: Box(1)) = begin end Accept
    initially imports(Box,Accept) begin var actual: Box(2) Accept(actual) end start
end Main
EOF
check_reference 6.4 'module assignment requires matching prototype arguments' <<'EOF'
type Main = module
    type Outer(seed: Integer) = module exports(Inner with(:=,=))
        type Inner = module exports(:=,=) var number: SignedInt := seed end Inner
    end Outer
    initially imports(Outer) begin
        var left: Outer(1) var right: Outer(2)
        var a: left.Inner var b: right.Inner a := b
    end start
end Main
EOF
check_reference 6.2.6 'collection Index requires exactly one pointer argument' <<'EOF'
type Main = module
    var cells: collection of SignedInt
    initially imports(var cells) begin const invalid := cells.Index end start
end Main
EOF
check_reference 6.2.6 'collection operation requires exactly one pointer argument' <<'EOF'
type Main = module imports(var systemZone)
    var cells: checkable collection of SignedInt
    initially imports(var cells, var systemZone) begin cells.Free end start
end Main
EOF
check_reference 6.2.6 'collection zone requires a machine-dependent module variable' <<'EOF'
type Main = module type Zone = module end Zone var arena: Zone var cells: collection of SignedInt in arena end Main
EOF
check_reference 6.2.6 'collection zone requires exported storageBlocks' <<'EOF'
type Main = machine dependent module
    type Zone = machine dependent module end Zone
    var arena: Zone
    var cells: collection of SignedInt in arena
end Main
EOF
check_reference 6.5 'converter argument requires' <<'EOF'
type Main = machine dependent module
    type Payload = module var word: UnsignedInt end Payload
    converter Encode(Payload) returns UnsignedInt
    const invalid := Encode(Payload)
end Main
EOF
check_reference 6.4 'array argument requires identical index and component types, including packing' <<'EOF'
type Main = module
    const seed: packed array 1..2 of SignedInt := (1,2)
    function First(values: array 1..2 of SignedInt) returns result: SignedInt = begin return(values(1)) end First
    type Row = record var number: SignedInt := First(seed) end Row
    var item: Row
end Main
EOF
check_reference 7 'record field initializer is outside the field subrange' <<'EOF'
type Main = module type Row = record var number: 1..3 := 4 end Row var item: Row end Main
EOF
check_reference 7 'fixed-address component requires a machine-dependent module component declaration' <<'EOF'
type Main = module type Row = record var word(at 4096): SignedInt end Row var item: Row end Main
EOF
check_reference 6.1.3 'subrange upper bound of a record component must be manifest' <<'EOF'
type Main = module
    function Upper(seed: Integer) returns result: SignedInt = begin return(3) end Upper
    type Row = record var number: 0..Upper(1) end Row
    var item: Row
end Main
EOF
check_reference 6.1.3 'subrange upper bound of an array component must be manifest' <<'EOF'
type Main = module
    function Upper(seed: Integer) returns result: SignedInt = begin return(3) end Upper
    var item: array 1..2 of 0..Upper(1)
end Main
EOF
check_reference 6 "type definition must not call function 'Read' because it imports variable 'state'" <<'EOF'
type Main = module
    var state: SignedInt := 3
    function Read(dummy: Integer) returns result: SignedInt = imports(state) begin return(state) end Read
    type Row = record var number: SignedInt := Read(1) end Row
    var item: Row
end Main
EOF
check_reference 7 "record field 'number' requires a manifest Integer constant" <<'EOF'
type Main = module
    function Fixed(seed: Integer) returns result: SignedInt = begin return(7) end Fixed
    type Row = record var number: SignedInt end Row
    const invalid: Row := (Fixed(1))
end Main
EOF
check_reference 7 'record constant component differs from its type-defined value' <<'EOF'
type Main = module
    type Row = record const stamp := 7 var number: SignedInt end Row
    const invalid: Row := (8, 1)
end Main
EOF
check_reference 7 'record constant component differs from its type-defined value' <<'EOF'
type Main = module
    type Row = record const values: array 1..2 of SignedInt := (1,2) var number: SignedInt end Row
    const invalid: Row := ((3,4),1)
end Main
EOF
check_reference 7 'record constant component is outside the field subrange' <<'EOF'
type Main = module type Row = record var number: 1..3 end Row const invalid: Row := (4) end Main
EOF
check_reference 7 'array constant component is outside the element subrange' <<'EOF'
type Main = module const invalid: array 1..1 of 1..3 := (4) end Main
EOF
check_reference 6.4 'record field initializer requires an identical record type, including field initializers' <<'EOF'
type Main = module
    type First = record var number: SignedInt := 1 end First
    const seed: First := (1)
    type Second = record var number: SignedInt := 2 end Second
    type Holder = record var nested: Second := seed end Holder
    var item: Holder
end Main
EOF
check_reference 6.4 'record field initializer requires an identical array type, including packing' <<'EOF'
type Main = module
    const seed: packed array 1..2 of SignedInt := (1,2)
    type Holder = record var values: array 1..2 of SignedInt := seed end Holder
    var item: Holder
end Main
EOF
check_reference 6.4 'array constant component requires identical array types, including packing' \
    < tests/cases/arrays/array-literal-source-known-mismatch-328fee89.euc
check_reference 6.4 'array constant component requires identical array types, including packing' \
    < tests/cases/records/record-dynamic-literals-named-array-bounds-f79fc835.euc
check_reference 7 'structured constant requires manifest components' <<'EOF'
type Main = module
    function Fixed(seed: Integer) returns result: SignedInt = begin return(7) end Fixed
    type Row(tag: Boolean) = record case tag of
        false => var number: SignedInt end false
        true => var number: SignedInt end true
    end case end Row
    procedure Build(var target: Row(parameter)) = imports(Fixed) begin
        const invalid: target.ItsType := (Fixed(1))
    end Build
    initially imports(Row, Build) begin var item: Row(false) Build(item) end start
end Main
EOF
check_reference 6.2.6 'New requires a value for unknown prototype parameter' <<'EOF'
type Main = module imports(var systemZone)
    type Item(extent: Integer) = array 1..extent of SignedInt
    initially imports(Item, var systemZone) begin
        var cells: collection of Item(unknown)
        var p: ^cells := cells.nil
        cells.New(p)
    end start
end Main
EOF
check_reference 6.2.6 'New has too many actual parameters for the collection object type' <<'EOF'
type Main = module imports(var systemZone)
    type Item(extent: Integer) = array 1..extent of SignedInt
    initially imports(Item, var systemZone) begin
        var cells: collection of Item(unknown)
        var p: ^cells := cells.nil
        cells.New(p, 1, 2)
    end start
end Main
EOF
check_reference 6.3 "argument for prototype parameter 'n' requires Integer; found Boolean" <<'EOF'
type Main = module type Item(n: Integer) = array 1..2 of SignedInt var original: Item(true) end Main
EOF
check_reference 6.3 "argument for prototype parameter 'n' is outside the declared subrange" <<'EOF'
type Main = module type Item(n: 1..3) = array 1..n of SignedInt var original: Item(4) end Main
EOF
check_reference 6.3 "argument for prototype parameter 'k' is outside the declared subrange" <<'EOF'
type Main = module type Item(n: Integer, k: 0..n) = array 1..n of SignedInt var original: Item(3, 4) end Main
EOF
check_reference 6.3 "prototype 'ObjectType' requires actual parameters" <<'EOF'
type Main = module
    type Payload(n: Integer) = array 1..n of SignedInt
    var cells: collection of Payload(unknown)
    type Item = cells.ObjectType
end Main
EOF
check_reference 6 'declaration requires a type, found a value of type Integer' <<'EOF'
type Main = module const n := 1 type Wrong = n end Main
EOF
check_reference 11 'function result type containing final actions is not assignable' <<'EOF'
type Main = module
    type Resource = module finally begin end finish end Resource
    function Create returns result: Resource = begin end Create
end Main
EOF
check_reference 6.3 'prototype parameter type must be assignable' <<'EOF'
type Main = module
    type Resource = module finally begin end finish end Resource
    type Item(value: Resource) = array 1..1 of SignedInt
end Main
EOF
check_reference 9.2.2.2 'case selector requires Boolean; found type Boolean' <<'EOF'
type Main = module initially begin case Boolean of false => end false true => end true end case end start end Main
EOF
check_reference 6.2.3.5 'abstraction functions are not callable' <<'EOF'
type Main = module
    initially begin Model end start
    abstraction function Model = forward
    invariant(true)
end Main
EOF
cat > "$work/first-library.euc" <<'EOF'
type Library = module end Library
EOF
cat > "$work/second-library.euc" <<'EOF'
type Library = module end Library
EOF
check_reference 7.3.1 "conflicting imports of 'Library'" <<EOF
include Library from '$work/first-library.euc'; Library from '$work/second-library.euc'
type Main = module end Main
EOF
check_reference 7 'fixed-address components must belong directly to a machine-dependent module' <<'EOF'
type Device = machine dependent module var word(at 4096): SignedInt end Device
type Main = machine dependent module imports(Device) type Devices = array 1..2 of Device end Main
EOF
check_reference 7 'fixed-address component requires a machine-dependent module component declaration' <<'EOF'
type Main = module var word(at 4096): SignedInt end Main
EOF
check_reference 7 'fixed-address component requires a manifest type' <<'EOF'
type Main = machine dependent module
    function Upper(seed: Integer) returns result: SignedInt = begin return(7) end Upper
    type Small = 0..Upper(1)
    var item(at 4096): Small
end Main
EOF
check_reference 7 'fixed address requires a nonnegative manifest Integer' <<'EOF'
type Main = machine dependent module var word(at -1): SignedInt end Main
EOF
check_reference 3.1 'unterminated comment' <<'EOF'
type Main = module { unfinished comment
EOF
check_reference 3.1 'unexpected source character' <<'EOF'
type Main = module @ end Main
EOF
check_reference 4 'invalid character literal' <<'EOF'
type Main = module const invalid := $$X end Main
EOF
check_reference 6.2.3.3 'numeric character escape requires a machine-dependent module' <<'EOF'
type Main = module const invalid := '$065' end Main
EOF
check_reference 6.2.3.3 'numeric character escape requires a machine-dependent module' <<'EOF'
type Main = module const invalid := false and ('$000' = '$000') end Main
EOF
check_reference 6.2.3.3 'machine code body requires a machine-dependent enclosing module' <<'EOF'
type Main = module procedure Run = code 0 end Run end Main
EOF
check_reference 6.2.3.3 'machine-dependent module declaration requires a machine-dependent enclosing module' <<'EOF'
type Main = module type Device = machine dependent module end Device end Main
EOF
check_reference 6.2.3.3 'machine-dependent record requires a machine-dependent enclosing module' <<'EOF'
type Main = module type Word = machine dependent record var field(at 0): SignedInt end Word end Main
EOF
check_reference 6.2.4 'machine record alignment requires a positive manifest power of two' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record aligned mod 3 var field(at 0): SignedInt end Word
end Main
EOF
check_reference 6.2.4 'machine record field position requires a nonnegative manifest Integer' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at -1): SignedInt end Word
end Main
EOF
check_reference 6.2.4 'machine-dependent record must not define a prototype' <<'EOF'
type Main = machine dependent module
    type Word(size: Integer) = machine dependent record var field(at 0): SignedInt end Word
end Main
EOF
check_reference 10 'machine code byte requires a manifest Integer in 0 .. 255' <<'EOF'
type Main = machine dependent module
    function ByteValue(seed: Integer) returns result: SignedInt = begin return(0) end ByteValue
    procedure Run = imports(ByteValue) code ByteValue(1) end Run
end Main
EOF
check_reference 6.2.4 'machine record field is too small for its type' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 0 bits 0..0): 0..3 end Word
    var item: Word
end Main
EOF
check_reference 10 'machine code byte requires a manifest Integer in 0 .. 255' <<'EOF'
type Main = machine dependent module procedure Run = code true end Run end Main
EOF
check_reference 6.2.4 'machine record fields overlap' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record
        var first(at 0): SignedInt
        var second(at 0): SignedInt
    end Word
    var item: Word
end Main
EOF
grep -F "overlapping field 'first' is declared here" "$work/err" > /dev/null
check_reference 6.2.4 'only the last machine record variable field may have nonmanifest bit bounds' <<'EOF'
type Main = machine dependent module
    function Width(seed: Integer) returns result: SignedInt = begin return(63) end Width
    const count := Width(1)
    type Word = machine dependent record
        var first(at 0 bits 0..count): SignedInt
        var second(at 8): SignedInt
    end Word
    var item: Word
end Main
EOF
check_reference 6.2.4 'only the last machine record variable field may have nonmanifest bit bounds' <<'EOF'
type Main = machine dependent module
    function Start(seed: Integer) returns result: SignedInt = begin return(0) end Start
    const offset := Start(1)
    type Word = machine dependent record
        var first(at 0 bits offset..63): SignedInt
        var second(at 8): SignedInt
    end Word
    var item: Word
end Main
EOF
check_unreferenced_machine_rule() {
    expected_message=$1
    cat > "$work/machine-rule.euc"
    result=0
    "$compiler" --enable-real --emit-c "$work/machine-rule.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
    test "$result" -eq 1
    test ! -s "$work/out"
    test ! -e "$work/output.c"
    grep -F "$expected_message" "$work/err" > /dev/null
    if grep -F '[Report ' "$work/err"; then exit 1; fi
}
check_unreferenced_machine_rule 'module type containing collection state has no value equality' <<'EOF'
type Main = module
    type Box = module exports(=) var cells: collection of SignedInt end Box
    initially imports(Box) begin
        var first: Box
        var second: Box
        const invalid := first = second
    end start
end Main
EOF
check_unreferenced_machine_rule 'module record component containing collection state has no value equality' <<'EOF'
type Main = module
    type Box = module exports(=) var cells: collection of SignedInt end Box
    type Wrapper = record var item: Box end Wrapper
    initially imports(Wrapper) begin
        var first: Wrapper
        var second: Wrapper
        const invalid := first = second
    end start
end Main
EOF
check_unreferenced_machine_rule 'module array constant requires module elements' <<'EOF'
type Main = module
    type Cell = module exports(:=) var number: SignedInt end Cell
    const source: array 1..2 of Real := (1.0,2.0)
    const invalid: array 1..2 of Cell := source
end Main
EOF
check_unreferenced_machine_rule 'module array constant requires module elements' <<'EOF'
type Main = module imports(IO)
    const source: array 1..2 of SignedInt := (1,2)
    const invalid: array 1..2 of IO.TextFile := source
end Main
EOF
check_unreferenced_machine_rule 'module array constant requires module elements' <<'EOF'
type Main = module imports(IO)
    type File = IO.TextFile
    const source: array 1..2 of SignedInt := (1,2)
    const invalid: array 1..2 of File := source
end Main
EOF
check_reference 6.2.1 'array index declaration requires a simple type' <<'EOF'
type Main = machine dependent module var values: array StorageUnit of SignedInt end Main
EOF
check_unreferenced_machine_rule 'array index type requires a finite Integer subrange' <<'EOF'
type Main = module var values: array Integer of SignedInt end Main
EOF
check_unreferenced_machine_rule 'C generation requires a finite scalar array index type' <<'EOF'
type Main = module var values: array Real of SignedInt end Main
EOF
check_reference 6.4 'array assignment requires identical index and component types, including packing' <<'EOF'
type Main = module
    initially begin
        const source: packed array 1..2 of SignedInt := (1,2)
        var target: array 1..2 of SignedInt
        target := source
    end start
end Main
EOF
check_unreferenced_machine_rule 'array assignment requires identical index and component types, including packing' <<'EOF'
type Main = module
    initially begin
        const source: packed array 1..2 of Real := (1.0,2.0)
        var target: array 1..2 of Real
        target := source
    end start
end Main
EOF
cat > "$work/zone-template.euc" <<'EOF'
type Main = machine dependent module imports(var systemZone)
    type Zone = machine dependent module imports(var systemZone)
        exports(Block, Link, var storageBlocks, Allocate, Deallocate)
        type Block = record var theStorage: StorageUnit end Block
        var storageBlocks: collection of Block
        type Link = ^storageBlocks
        procedure Allocate(size, alignment: UnsignedInt, var pointer: Link) = begin end Allocate
        procedure Deallocate(pointer: Link, size: UnsignedInt) = begin end Deallocate
    end Zone
    var arena: Zone
    var cells: collection of SignedInt in arena
end Main
EOF
# Compile-only witness for the zone ABI; the callback bodies are stubs.
"$compiler" --emit-c "$work/zone-template.euc" -o "$work/zone.c" > "$work/out" 2> "$work/err"
test -s "$work/zone.c"
test ! -s "$work/out"
test ! -s "$work/err"
sed 's/Allocate(size, alignment: UnsignedInt/Allocate(size, alignment: SignedInt/' "$work/zone-template.euc" |
    check_reference 6.2.6 'collection zone requires exported storageBlocks'
sed 's/var pointer: Link/pointer: Link/' "$work/zone-template.euc" |
    check_reference 6.2.6 'collection zone requires exported storageBlocks'
sed 's/Deallocate(pointer: Link/Deallocate(var pointer: Link/' "$work/zone-template.euc" |
    check_reference 6.2.6 'collection zone requires exported storageBlocks'
sed 's/Allocate(size, alignment: UnsignedInt/Allocate(size, alignment: Real/' "$work/zone-template.euc" |
    check_unreferenced_machine_rule 'collection zone requires exported storageBlocks'
sed 's/theStorage: StorageUnit/theStorage: Real/' "$work/zone-template.euc" |
    check_unreferenced_machine_rule 'collection zone requires exported storageBlocks'
check_unreferenced_machine_rule 'collection zone requires a machine-dependent module variable' <<'EOF'
type Main = machine dependent module var arena: Real var cells: collection of SignedInt in arena end Main
EOF
check_unreferenced_machine_rule 'machine record alignment requires a positive manifest power of two' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record aligned mod 1.0 var field(at 0): SignedInt end Word
end Main
EOF
check_unreferenced_machine_rule 'machine record field position requires a nonnegative manifest Integer' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 1.0): SignedInt end Word
end Main
EOF
check_unreferenced_machine_rule 'constant arithmetic exceeds the 64-bit target range' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record aligned mod (18446744073709551615+1)
        var field(at 0): SignedInt
    end Word
end Main
EOF
check_unreferenced_machine_rule 'constant arithmetic exceeds the 64-bit target range' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at (18446744073709551615+1)): SignedInt end Word
end Main
EOF
check_reference 6 'fixed address does not satisfy the variable type' <<'EOF'
type Main = machine dependent module var word(at 4097): SignedInt end Main
EOF
check_reference 6 'fixed address does not satisfy the variable type' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record aligned mod 64 var field(at 0 bits 0..5): 0..63 end Word
    var item(at 4097): array 1..2 of Word
end Main
EOF
check_reference 6 'machine record field violates its required alignment' <<'EOF'
type Main = machine dependent module
    type Inner = machine dependent record aligned mod 64 var field(at 0 bits 0..5): 0..63 end Inner
    type Outer = machine dependent record var field(at 1): Inner end Outer
    var item: Outer
end Main
EOF
check_reference 6.2.4 'machine record bits specification requires an Integer subrange' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 0 bits false..true): Boolean end Word
    var item: Word
end Main
EOF
check_reference 6.2.4 'machine record first bit must be nonnegative and bit positions must fit the native domain' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 0 bits -1..63): SignedInt end Word
    var item: Word
end Main
EOF
check_unreferenced_machine_rule 'machine record first bit must be nonnegative and bit positions must fit the native domain' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 0 bits 0..9223372036854775807): SignedInt end Word
    var item: Word
end Main
EOF
check_unreferenced_machine_rule 'machine record first bit must be nonnegative and bit positions must fit the native domain' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 0 bits 9223372036854775808..9223372036854775809): SignedInt end Word
    var item: Word
end Main
EOF
check_unreferenced_machine_rule 'subrange bounds require ordered simple values' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 0 bits 0.0..1.0): SignedInt end Word
    var item: Word
end Main
EOF
check_unreferenced_machine_rule 'fixed-address component requires a manifest type' <<'EOF'
type Main = machine dependent module var word(at 4097): Real end Main
EOF
check_unreferenced_machine_rule 'machine record field requires a specified standard representation' <<'EOF'
type Main = machine dependent module
    type Child = module var item: SignedInt end Child
    type Word = machine dependent record var field(at 0): Child end Word
    var item: Word
end Main
EOF
check_unreferenced_machine_rule 'machine code byte requires a manifest Integer in 0 .. 255' <<'EOF'
type Main = machine dependent module procedure Run = code 256 end Run end Main
EOF
check_unreferenced_machine_rule 'machine code byte requires a manifest Integer in 0 .. 255' <<'EOF'
type Main = machine dependent module
    function ByteValue(seed: Integer) returns result: Real = begin return(1.0) end ByteValue
    procedure Run = imports(ByteValue) code ByteValue(1) end Run
end Main
EOF
check_unreferenced_machine_rule 'machine record alignment requires a positive manifest power of two' <<'EOF'
type Main = machine dependent module
    function Alignment(seed: Integer) returns result: Real = begin return(1.0) end Alignment
    type Word = machine dependent record aligned mod Alignment(1) var field(at 0): SignedInt end Word
end Main
EOF
check_unreferenced_machine_rule 'machine record field position requires a nonnegative manifest Integer' <<'EOF'
type Main = machine dependent module
    function Position(seed: Integer) returns result: Real = begin return(1.0) end Position
    type Word = machine dependent record var field(at Position(1)): SignedInt end Word
end Main
EOF
check_unreferenced_machine_rule 'machine record field position requires a nonnegative manifest Integer' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field(at 18446744073709551615): SignedInt end Word
    var item: Word
end Main
EOF
cat > "$work/machine-rule.euc" <<'EOF'
type Main = machine dependent module
    type Device = machine dependent module end Device
    type Word = machine dependent record aligned mod 8
        var first(at 0 bits 0..1): 0..3
        var second(at 1 bits 0..0): Boolean
    end Word
    var item: Word
end Main
EOF
"$compiler" --emit-c "$work/machine-rule.euc" -o "$work/machine-rule.c" > "$work/out" 2> "$work/err"
test -s "$work/machine-rule.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_unreferenced_machine_rule 'machine record alignment requires a positive manifest power of two' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record aligned mod 9223372036854775808
        var field(at 0): SignedInt
    end Word
    var item: Word
end Main
EOF
check_unreferenced_machine_rule 'constant arithmetic exceeds the 64-bit target range' <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record
        var first(at 0 bits 0..(18446744073709551615+1)): SignedInt
        var second(at 8): SignedInt
    end Word
end Main
EOF
check_unreferenced_machine_rule "expected (, found ':'" <<'EOF'
type Main = machine dependent module
    type Word = machine dependent record var field: SignedInt end Word
end Main
EOF
cat > "$work/machine-tail.euc" <<'EOF'
type Main = machine dependent module
    function Width(seed: Integer) returns result: SignedInt = begin return(63) end Width
    const count := Width(1)
    type Word = machine dependent record
        var first(at 0): SignedInt
        var last(at 8 bits 0..count): SignedInt
        const marker := 1
    end Word
    var item: Word
end Main
EOF
"$compiler" --emit-c "$work/machine-tail.euc" -o "$work/machine-tail.c" > "$work/out" 2> "$work/err"
test -s "$work/machine-tail.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_unreferenced_machine_rule 'fixed address requires a nonnegative manifest Integer' <<'EOF'
type Main = machine dependent module var word(at 1.0): SignedInt end Main
EOF
check_unreferenced_machine_rule 'constant arithmetic exceeds the 64-bit target range' <<'EOF'
type Main = machine dependent module var word(at (18446744073709551615+1)): SignedInt end Main
EOF
printf 'type Main = module const invalid := $\377 end Main\n' |
    check_unreferenced_machine_rule 'invalid character literal'
printf 'type Main = module \377 end Main\n' |
    check_unreferenced_machine_rule 'unexpected source character'
cat > "$work/slash.euc" <<'EOF'
type Main = module const invalid := 1/2 end Main
EOF
result=0
"$compiler" --emit-c "$work/slash.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'unexpected source character' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/literal.euc" <<'EOF'
type Main = machine dependent module
    const message := '$065'
    const symbol := $$066
    const unicode := $é
end Main
EOF
"$compiler" --emit-c "$work/literal.euc" -o "$work/literal.c" > "$work/out" 2> "$work/err"
test -s "$work/literal.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_unreferenced_machine_rule 'type precondition is false' <<'EOF'
type Main = module not checked type Bad(n: Integer) = pre(n > 0) n..n var item: Bad(0) end Main
EOF
check_unreferenced_machine_rule 'module type precondition is false' <<'EOF'
type Main = module type Bad = pre(false) module end Bad var item: Bad end Main
EOF
check_unreferenced_machine_rule 'convert Real and integer values explicitly' <<'EOF'
type Main = module type Item(n: Integer) = array 1..2 of SignedInt var original: Item(1.0) end Main
EOF
check_unreferenced_machine_rule 'declaration requires a type, found a value of type Real' <<'EOF'
type Main = module const n := 1.0 type Wrong = n end Main
EOF
cat > "$work/io-type.euc" <<'EOF'
type Main = module imports(IO) type Invalid = array false..IO.Eof of SignedInt end Main
EOF
result=0
"$compiler" --emit-c "$work/io-type.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'type definition must not call IO.Eof' "$work/err" > /dev/null
if grep -F 'type definition must not call IO.Eof' "$work/err" | grep -F '[Report '; then exit 1; fi
cat > "$work/prototype.euc" <<'EOF'
type Main = module imports(var systemZone)
    type Payload(n: Integer) = pre(n > 0) array 1..n of SignedInt
    var cells: collection of Payload(unknown)
    type Item = cells.ObjectType(2)
    type Points = set of 1..3
    const selected := Points(1..2)
    initially imports(Payload, var systemZone) begin
        var objects: checkable collection of Payload(unknown)
        var p: ^objects := objects.nil
        objects.New(p, 2)
        objects.Free(p)
    end start
end Main
EOF
"$compiler" --emit-c "$work/prototype.euc" -o "$work/prototype.c" > "$work/out" 2> "$work/err"
test -s "$work/prototype.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_unreferenced_machine_rule 'record constant component is outside the native field domain' <<'EOF'
type Main = module type Row = record var number: SignedInt end Row const invalid: Row := (18446744073709551615) end Main
EOF
check_unreferenced_machine_rule 'record constant component differs from its type-defined value' <<'EOF'
type Main = module
    type Row = record const stamp: Real := 1.0 var number: SignedInt end Row
    const invalid: Row := (2.0, 1)
end Main
EOF
check_unreferenced_machine_rule "record field 'number' requires a manifest Real constant" <<'EOF'
type Main = module
    function Fixed(seed: Integer) returns result: Real = begin return(7.0) end Fixed
    type Row = record var number: Real end Row
    const invalid: Row := (Fixed(1))
end Main
EOF
check_unreferenced_machine_rule 'record field initializer requires an identical array type, including packing' <<'EOF'
type Main = module
    const seed: packed array 1..2 of Real := (1.0,2.0)
    type Holder = record var values: array 1..2 of Real := seed end Holder
    var item: Holder
end Main
EOF
cat > "$work/structured.euc" <<'EOF'
type Main = module
    type Row = record const stamp := 7 const values: array 1..2 of SignedInt := (1,2) var number: 1..3 end Row
    const original: Row := (7,(1,2),2)
    function Make(seed: Integer) returns result: array 1..2 of SignedInt = begin
        result(1) := seed result(2) := seed
    end Make
    type Holder = record const values: array 1..2 of SignedInt := Make(1) end Holder
    var item: Holder
    type Choice(tag: Boolean) = record case tag of
        false => var number: SignedInt end false
        true => var number: SignedInt end true
    end case end Choice
    procedure Build(var target: Choice(parameter)) = begin const saved: target.ItsType := (7) end Build
    initially imports(Choice, Build) begin var chosen: Choice(false) Build(chosen) end start
end Main
EOF
"$compiler" --emit-c "$work/structured.euc" -o "$work/structured.c" > "$work/out" 2> "$work/err"
test -s "$work/structured.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_unreferenced_machine_rule 'record field initializer is outside the native field domain' <<'EOF'
type Main = module
    type Row = record var number: SignedInt := 18446744073709551615 end Row
    var item: Row
end Main
EOF
check_unreferenced_machine_rule 'convert Real and integer values explicitly' <<'EOF'
type Main = module type Row = record var number: SignedInt := 1.0 end Row var item: Row end Main
EOF
check_unreferenced_machine_rule 'array argument requires identical index and component types, including packing' <<'EOF'
type Main = module
    const seed: packed array 1..2 of Real := (1.0,2.0)
    function First(values: array 1..2 of Real) returns result: Real = begin return(values(1)) end First
    type Row = record var number: Real := First(seed) end Row
    var item: Row
end Main
EOF
check_unreferenced_machine_rule 'machine record field requires a specified standard representation' <<'EOF'
type Main = machine dependent module
    type Plain = record var number: SignedInt end Plain
    type Raw = machine dependent record var field(at 0): Plain end Raw
    var item: Raw
end Main
EOF
check_unreferenced_machine_rule 'constant arithmetic exceeds the 64-bit target range' <<'EOF'
type Main = module type Row = record var number: 0..(18446744073709551615+1) end Row var item: Row end Main
EOF
cat > "$work/layout-context.euc" <<'EOF'
type Main = module
    const offset := 3
    function Add(seed: Integer) returns result: SignedInt = imports(offset) begin return(seed + offset) end Add
    function Extent(seed: Integer) returns result: SignedInt = begin return(2) end Extent
    const count := Extent(1)
    var values: array 1..count of SignedInt
    const pair: array 1..2 of SignedInt := (1,2)
    function First(items: array 1..2 of SignedInt) returns result: SignedInt = begin return(items(1)) end First
    type Row = record var number: 1..4 := Add(1) var head: SignedInt := First(pair) end Row
    type Item(n: Integer) = array 1..n of SignedInt
    type Holder = record const data: Item(2) := (1,2) end Holder
    var rowValue: Row
    var holderValue: Holder
end Main
EOF
"$compiler" --emit-c "$work/layout-context.euc" -o "$work/layout-context.c" > "$work/out" 2> "$work/err"
test -s "$work/layout-context.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_unreferenced_machine_rule 'module reference parameter requires the same module type' <<'EOF'
type Main = module imports(IO)
    procedure Accept(var stream: IO.TextFile) = begin end Accept
    initially imports(IO,Accept) begin var candidate: IO.BinaryFile Accept(candidate) end start
end Main
EOF
check_unreferenced_machine_rule 'module reference parameter requires the same module type' <<'EOF'
type Main = module imports(IO)
    type TextAlias = IO.TextFile
    type BinaryAlias = IO.BinaryFile
    procedure Accept(var stream: TextAlias) = begin end Accept
    initially imports(BinaryAlias,Accept) begin var candidate: BinaryAlias Accept(candidate) end start
end Main
EOF
cat > "$work/module-identity.euc" <<'EOF'
type Main = module
    type Box(n: Integer) = module self exports(:=,=,Get)
        var number: SignedInt := n
        function Get(dummy: Integer) returns result: SignedInt = imports(self) begin return(self.number) end Get
    end Box
    type Alias = Box(3)
    type Holder = module imports(Box) exports(:=,=) var child: Box(3) end Holder
    procedure ByValue(item: Alias) = begin end ByValue
    procedure ByRef(var item: Alias) = begin end ByRef
    initially imports(Box,Alias,Holder,ByValue,ByRef) begin
        var first: Alias var second: Box(3)
        var left: Holder var right: Holder
        first := second left := right
        assert(first = second and left = right and first.Get(1) = 3)
        ByValue(first) ByRef(second)
    end start
end Main
EOF
"$compiler" --emit-c "$work/module-identity.euc" -o "$work/module-identity.c" > "$work/out" 2> "$work/err"
test -s "$work/module-identity.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_unreferenced_machine_rule 'reference parameter requires identical scalar types, including subrange bounds' <<'EOF'
type Main = module
    procedure Touch(maximum: UnsignedInt, var item: 0..maximum) = begin end Touch
    initially imports(Touch) begin var scalar: 0..2 := 1 Touch(2,scalar) end start
end Main
EOF
check_unreferenced_machine_rule 'convert Real and integer values explicitly' <<'EOF'
type Main = module
    procedure Touch(var item: Real) = begin end Touch
    initially imports(Touch) begin var original: SignedInt := 1 Touch(original) end start
end Main
EOF
cat > "$work/routine-context.euc" <<'EOF'
type Main = machine dependent module
    procedure Touch(maximum: SignedInt, var item: -2..maximum) = begin item := item end Touch
    function Identity(seed: SignedInt) returns result: SignedInt = begin return(seed) end Identity
    procedure Native = code 195 end Native
    initially imports(Touch,Identity,Native) begin
        var scalar: -2..2 := 1
        var values: array 1..2 of -2..2
        values(1) := 1
        Touch(2,scalar) Touch(2,values(1))
        assert(Identity(1) = 1 and values(1) = 1)
        Native
    end start
end Main
EOF
"$compiler" --emit-c "$work/routine-context.euc" -o "$work/routine-context.c" > "$work/out" 2> "$work/err"
test -s "$work/routine-context.c"
test ! -s "$work/out"
test ! -s "$work/err"
check_reference 6.2.3.3 'StorageUnit address requires a machine-dependent enclosing module' <<'EOF'
type Main = module var cell: StorageUnit const location := cell.address end Main
EOF
check_reference 6.2.4 'machine record variable fields cannot be exported' <<'EOF'
type Main = machine dependent module exports(Word with(var field))
    type Word = machine dependent record var field(at 0): SignedInt end Word
end Main
EOF
check_reference 7 'fixed-address variable overlaps another fixed-address variable' <<'EOF'
type Main = machine dependent module
    var first(at 4096): SignedInt
    var second(at 4096): SignedInt
end Main
EOF
check_reference 7 'module type with fixed-address components already has a variable instance' <<'EOF'
type Device = machine dependent module var word(at 4096): SignedInt end Device
type Main = machine dependent module imports(Device) var first: Device var second: Device end Main
EOF
cat > "$work/fixed-storage.euc" <<'EOF'
type Device = machine dependent module var word(at 4096): SignedInt end Device
type Main = machine dependent module imports(Device) exports(Word with(:=))
    type Word = machine dependent record var field(at 0): SignedInt end Word
    var deviceValue: Device
    var second(at 4104): SignedInt
    var cell: StorageUnit
    const location := cell.address
end Main
EOF
"$compiler" --emit-c "$work/fixed-storage.euc" -o "$work/fixed-storage.c" > "$work/out" 2> "$work/err"
test -s "$work/fixed-storage.c"
test ! -s "$work/out"
test ! -s "$work/err"
cat > "$work/fixed-storage.euc" <<'EOF'
type Main = machine dependent module
    type Child = module var item: SignedInt end Child
    type Payload = record var nested: Child end Payload
    var item(at 4096): Payload
end Main
EOF
result=0
"$compiler" --emit-c "$work/fixed-storage.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'fixed-address module components require a defined standard representation' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
check_reference 6.2.3.1 'export ranges require an enumerated type' <<'EOF'
type Main = module exports(T with(1..2)) type T = 1..3 end Main
EOF
check_reference 6.2.3.1 'enumeration export bounds must belong to the exported enumeration' <<'EOF'
type Main = module exports(Color with(false..true)) type Color = (red, blue) end Main
EOF
check_reference 6.2.3.1 'enumeration export bounds must be manifest constants' <<'EOF'
type Main = module exports(Color with(lower..blue))
    type Color = (red, blue)
    function Pick(seed: Integer) returns result: Color = imports(Color) begin return(red) end Pick
    const lower := Pick(1)
end Main
EOF
check_reference 6.2.3.1 'enumeration export range must name local module components' <<'EOF'
type Other = module exports(Color with(red..blue)) type Color = (red, blue) end Other
type Main = module imports(Other) exports(Other.Color.red..Other.Color.blue) end Main
EOF
grep -F 'cannot expand enumeration export range' "$work/err" > /dev/null
if grep -F 'cannot expand enumeration export range' "$work/err" | grep -F '[Report '; then exit 1; fi
cat > "$work/enum-export.euc" <<'EOF'
type Library = module exports(Color with(:=, red..blue)) type Color = (red, green, blue) end Library
type Main = module imports(Library) const item := Library.Color.green end Main
EOF
"$compiler" --emit-c "$work/enum-export.euc" -o "$work/enum-export.c" > "$work/out" 2> "$work/err"
test -s "$work/enum-export.c"
test ! -s "$work/out"
test ! -s "$work/err"
cat > "$work/enum-export.euc" <<'EOF'
type Main = module exports(1.0..2.0) end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/enum-export.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'enumeration export bounds must belong to the exported enumeration' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/enum-export.euc" <<'EOF'
type Main = module exports((18446744073709551615+1)..(18446744073709551615+2)) end Main
EOF
result=0
"$compiler" --emit-c "$work/enum-export.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'constant arithmetic exceeds the 64-bit target range' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
check_reference 4 'invalid octal number' <<'EOF'
type Main = module const value := 89#8 end Main
EOF
check_reference 4 'expected base suffix #8 or #16' <<'EOF'
type Main = module const value := 10#2 end Main
EOF
check_reference 4 'invalid string character or escape' <<'EOF'
type Main = module const value := '$X' end Main
EOF
check_reference 4 'unterminated string literal' <<'EOF'
type Main = module const value := 'unfinished
EOF
check_reference 6.1.2 "standard function 'Abs' expects 1 argument, found 2" <<'EOF'
type Main = module const invalid := Abs(1, 2) end Main
EOF
check_reference 6.1.2 "argument 1 of standard function 'Abs' requires an Integer value" <<'EOF'
type Main = module const invalid := Abs(true) end Main
EOF
check_reference 6.1.2 "argument 1 of standard function 'Odd' requires an Integer value" <<'EOF'
type Main = module const invalid := Odd($A) end Main
EOF
check_reference 6.1.2 "argument 1 of standard function 'Chr' requires an Integer value" <<'EOF'
type Main = module const invalid := Chr(false) end Main
EOF
check_reference 6.1.2 "scalar standard component 'Succ' requires a finite simple type" <<'EOF'
type Main = module const invalid := Integer.Succ(1) end Main
EOF
check_reference 6.1.1 "standard function 'Min' expects 2 arguments, found 1" <<'EOF'
type Main = module type Small = 1 .. 3 const invalid := Small.Min(1) end Main
EOF
check_reference 6.1.1 "argument 1 of standard function 'Succ' requires" <<'EOF'
type Main = module type Color = (red, blue) const invalid := Color.Succ(1) end Main
EOF
check_reference 6.1.1 "argument 1 of standard function 'Ord' requires" <<'EOF'
type Main = module type Color = (red, blue) const invalid := Color.Ord(true) end Main
EOF
check_reference 6.1.1 "argument 2 of standard function 'Max' requires" <<'EOF'
type Main = module type Color = (red, blue) const invalid := Color.Max(red, false) end Main
EOF
check_reference 6.1.1 "standard function 'Min': second argument is outside the scalar type" <<'EOF'
type Main = module type Small = 1 .. 3 const invalid := Small.Min(1, 4) end Main
EOF
check_reference 6.1.1 "standard function 'Succ': successor is outside the scalar type" <<'EOF'
type Main = module type Small = 1 .. 3 const invalid := Small.Succ(3) end Main
EOF
check_reference 6.1.1 "standard function 'Pred': predecessor is outside the scalar type" <<'EOF'
type Main = module type Color = (red, blue) const invalid := Color.Pred(red) end Main
EOF
check_reference 6.1.1 "standard function 'Val': ordinal is outside the scalar type" <<'EOF'
type Main = module type Small = 1 .. 3 const invalid := Small.Val(3) end Main
EOF
check_reference 6.1.1 "standard function 'Val': ordinal must not be negative" <<'EOF'
type Main = module type Small = 1 .. 3 const invalid := Small.Val(-1) end Main
EOF
check_reference 7 'initializer requires Char; found Boolean' <<'EOF'
type Main = module const invalid: Char := true end Main
EOF
check_reference 7 'initializer requires Integer; found type Integer' <<'EOF'
type Main = module const invalid := Integer end Main
EOF
check_reference 7 'array constant components must be manifest' <<'EOF'
type Main = module
    function Value returns result: SignedInt = begin return (1) end Value
    const invalid: array 1 .. 2 of SignedInt := (Value, 2)
end Main
EOF
check_reference 7 'array constant component requires Integer; found Boolean' <<'EOF'
type Main = module const invalid: array 1 .. 2 of SignedInt := (1, true) end Main
EOF
check_reference 7 'array constant component requires Integer; found a structured constant' <<'EOF'
type Main = module const invalid: array 1 .. 2 of SignedInt := ((1, 2), 3) end Main
EOF
check_reference 7 'array constant requires 2 components, found 3' <<'EOF'
type Main = module const invalid: array 1 .. 2 of SignedInt := (1, 2, 3) end Main
EOF
check_reference 7 'record constant component count does not match its field count' <<'EOF'
type Main = module
    type Pair = record var x, y: SignedInt end Pair
    const invalid: Pair := (1, 2, 3)
end Main
EOF
check_reference 7 'array constant component count does not match its index domain' <<'EOF'
type Main = module
    const values: array 1 .. 2 of SignedInt := (1, 2, 3)
    const invalid := values(1)
end Main
EOF
check_reference 7 'record constant component count does not match its field count' <<'EOF'
type Main = module
    type Pair = record var x, y: SignedInt end Pair
    const values: Pair := (1, 2, 3)
    const invalid := values.x
end Main
EOF
check_reference 7 'array constant requires a parenthesized initializer for each dimension' <<'EOF'
type Main = module
    const invalid: array 1 .. 1 of array 1 .. 1 of SignedInt := (42)
end Main
EOF
check_reference 7 'record constant requires a parenthesized initializer for each record level' <<'EOF'
type Main = module
    type Inner = record var x: SignedInt end Inner
    type Outer = record var nested: Inner end Outer
    const invalid: Outer := (42)
end Main
EOF
check_reference 9.1.1 'assignment requires Integer; found Boolean' <<'EOF'
type Main = module
    initially begin var value: SignedInt := 0 value := true end start
end Main
EOF
check_reference 9.1.1 'assignment requires a set with the same base type' <<'EOF'
type Main = module
    type Small = set of 1 .. 2
    type Larger = set of 1 .. 3
    initially imports (Small, Larger) begin
        var value: Small := Small()
        value := Larger()
    end start
end Main
EOF
check_reference 6.4 'scalar value requires the same opaque type' <<'EOF'
type Left = module exports (T with (:=)) type T = 1 .. 3 end Left
type Right = module exports (T with (:=)) type T = 1 .. 3 end Right
type Main = module imports (Left, Right)
    var target: Left.T
    var source: Right.T
    initially imports (var target, source) begin target := source end start
end Main
EOF
check_reference 6.4 "opaque scalar prototype argument 'n' does not match" <<'EOF'
type Library = module exports (T with (:=)) type T(n: Integer) = 1 .. n end Library
type Main = module imports (Library)
    var target: Library.T(2)
    var source: Library.T(3)
    initially imports (var target, source) begin target := source end start
end Main
EOF
check_reference 6.4 'aggregate value requires the same opaque type' <<'EOF'
type Left = module exports (T with (:=)) type T = array 1 .. 2 of SignedInt end Left
type Right = module exports (T with (:=)) type T = array 1 .. 2 of SignedInt end Right
type Main = module imports (Left, Right)
    var target: Left.T
    var source: Right.T
    initially imports (var target, source) begin target := source end start
end Main
EOF
check_reference 6.4 "opaque scalar exporting module argument 'n' does not match" <<'EOF'
type Library(n: Integer) = module exports (T with (:=)) type T = 1 .. n end Library
type Main = module imports (Library)
    var target: Library(2).T
    var source: Library(3).T
    initially imports (var target, source) begin target := source end start
end Main
EOF
check_reference 6.2.3.1 "opaque scalar type does not export operation ':=' in this scope" <<'EOF'
type Library = module exports (T) type T = 1 .. 3 end Library
type Main = module imports (Library)
    var target: Library.T
    var source: Library.T
    initially imports (var target, source) begin target := source end start
end Main
EOF
check_reference 9.1.3 'function return requires Boolean; found Integer' <<'EOF'
type Main = module
    function Value returns result: Boolean = begin return (1) end Value
end Main
EOF
check_reference 9.1.3 'function return requires a set with the same base type' <<'EOF'
type Main = module
    type Small = set of 1 .. 2
    type Larger = set of 1 .. 3
    function Value returns result: Small = imports (Larger) begin return (Larger(1)) end Value
end Main
EOF
check_reference 10 "'parameter' requires a routine parameter type" <<'EOF'
type Main = module
    type Box(n: Integer) = array 1 .. n of SignedInt
    var invalid: Box(parameter)
end Main
EOF
check_reference 10 "'parameter' requires a routine parameter type, not a prototype declaration" <<'EOF'
type Main = module
    type Box(n: Integer) = array 1 .. n of SignedInt
    type Wrapper(k: Integer) = Box(parameter)
end Main
EOF
check_reference 6.3 "'unknown' requires a collection object type" <<'EOF'
type Main = module
    type Box(n: Integer) = array 1 .. n of SignedInt
    var invalid: Box(unknown)
end Main
EOF
check_reference 6.3 "'any' requires a prototype parameter used only as a variant tag" <<'EOF'
type Main = module
    type Box(n: Integer) = array 1 .. n of SignedInt
    var invalid: Box(any)
end Main
EOF
check_reference 7.4 'reference parameter requires identical scalar types, including subrange bounds' <<'EOF'
type Main = module
    procedure Use(readonly value: 1 .. 3) = begin end Use
    initially imports (Use) begin var value: 1 .. 4 := 1 Use(value) end start
end Main
EOF
check_reference 7 "call of 'Change' requires writable access to imported variable 'shared'" <<'EOF'
type Main = module
    var shared: SignedInt := 0
    procedure Change = imports (var shared) begin shared := 1 end Change
    procedure Use = imports (Change, readonly shared) begin Change end Use
end Main
EOF
check_reference 6.2.3.1 "exported component 'value' uses inaccessible type dependency 'Hidden'" <<'EOF'
type Main = module exports (var value)
    type Hidden = 1 .. 3
    var value: Hidden := 1
end Main
EOF
check_reference 6.2.3.1 "exported component 'value' uses inaccessible type dependency 'Hidden'" <<'EOF'
type Main = module exports (value)
    type Hidden = 1 .. 3
    const value: Hidden := 1
end Main
EOF
check_reference 6.2.3.1 "exported component 'Read' uses inaccessible type dependency 'Hidden'" <<'EOF'
type Main = module exports (Read)
    type Hidden = 1 .. 3
    function Read returns result: Hidden = imports (Hidden) begin return (1) end Read
end Main
EOF
check_reference 6.2.3.1 "exported component 'Use' uses inaccessible type dependency 'Hidden'" <<'EOF'
type Main = module exports (Use)
    type Hidden = 1 .. 3
    procedure Use(value: Hidden) = imports (Hidden) begin end Use
end Main
EOF
check_reference 6.2.3.1 'assignment cannot be exported by a module with a final action' <<'EOF'
type Main = module exports (:=)
    finally begin end finish
end Main
EOF
check_reference 6.2.3.1 "':=' cannot be exported by a module that imports variables" <<'EOF'
type Main = module
    var shared: SignedInt := 0
    type Nested = module imports (shared) exports (:=) end Nested
end Main
EOF
check_reference 6.2.3.1 "'=' cannot be exported by a module that imports variables" <<'EOF'
type Main = module
    var shared: SignedInt := 0
    type Nested = module imports (shared) exports (=) end Nested
end Main
EOF
check_reference 7.3.1 "duplicate explicit import of 'shared'" <<'EOF'
type Main = module
    var shared: SignedInt := 0
    procedure Use = imports (shared, shared) begin end Use
end Main
EOF
check_reference 7.4 'reference arguments overlap through a collection' <<'EOF'
type Main = module
    var cells: collection of SignedInt
    var pointer: ^cells
    procedure Use(var pool: collection of SignedInt, readonly item: SignedInt) = begin end Use
    initially imports (var cells, pointer, Use) begin Use(cells, pointer^) end start
end Main
EOF
check_reference 7.4 'reference argument overlaps an imported variable through a collection' <<'EOF'
type Main = module
    var cells: collection of SignedInt
    var pointer: ^cells
    procedure Use(readonly item: SignedInt) = imports (cells) begin end Use
    initially imports (cells, pointer, Use) begin Use(pointer^) end start
end Main
EOF
check_reference 7.4 'imported variables overlap through a collection' <<'EOF'
type Main = module
    var cells: collection of SignedInt
    var pointer: ^cells
    bind item to pointer^
    procedure Use = imports (cells, item) begin end Use
end Main
EOF
check_reference 7.4 'exported variables overlap through a collection' <<'EOF'
type Main = module exports (cells, item)
    var cells: collection of SignedInt
    var pointer: ^cells
    bind item to pointer^
end Main
EOF
check_reference 8 'set element requires a value or simple type compatible with the base type' <<'EOF'
type Main = module type Points = set of 1 .. 3 const invalid := Points(true) end Main
EOF
check_reference 6.1.2 'StorageUnit values have no value operators' <<'EOF'
type Main = module
    var first, second: StorageUnit
    const invalid := first = second
end Main
EOF
check_reference 6.2.6 'collections have no value operators' <<'EOF'
type Main = module
    var first, second: collection of SignedInt
    const invalid := first = second
end Main
EOF
check_reference 6 'values containing collection state cannot be assigned' <<'EOF'
type Main = module
    type Store = module var cells: collection of SignedInt end Store
    initially imports (Store) begin var first, second: Store first := second end start
end Main
EOF
check_reference 6 'type containing collection state is not assignable' <<'EOF'
type Main = module
    type Store = module var cells: collection of SignedInt end Store
    var original: Store
    const invalid := original
end Main
EOF
check_reference 6 'type containing collection state is not assignable' <<'EOF'
type Main = module
    type Store = module var cells: collection of SignedInt end Store
    procedure Use(value: Store) = imports (Store) begin end Use
end Main
EOF
check_reference 6 'type containing collection state is not assignable' <<'EOF'
type Main = module
    type Store = module var cells: collection of SignedInt end Store
    var original: Store
    var invalid: Store := original
end Main
EOF
check_reference 6 'type containing collection state is not assignable' <<'EOF'
type Main = module
    type Store = module var cells: collection of SignedInt end Store
    function Value returns result: Store = imports (Store) begin end Value
end Main
EOF
check_reference 6.5 "converter 'Recode' expects 1 argument, found 2" <<'EOF'
type Main = machine dependent module
    converter Recode(SignedInt) returns UnsignedInt
    const invalid := Recode(1, 2)
end Main
EOF
check_reference 6.5 'converter argument requires Integer; found Boolean' <<'EOF'
type Main = machine dependent module
    converter Recode(SignedInt) returns UnsignedInt
    const invalid := Recode(true)
end Main
EOF
check_reference 6.5 'converter argument requires a procedure identifier' <<'EOF'
type Main = machine dependent module
    converter Address(procedure) returns UnsignedInt
    const invalid := Address(1)
end Main
EOF
check_reference 6.5 'converter argument requires a function identifier' <<'EOF'
type Main = machine dependent module
    converter Address(function) returns UnsignedInt
    procedure Action = begin end Action
    const invalid := Address(Action)
end Main
EOF
check_reference 6.5 'converter source requires a type, found a value' <<'EOF'
type Main = machine dependent module
    const value := 1
    converter Recode(value) returns UnsignedInt
end Main
EOF
check_reference 6.5 'converter target requires a type, found a value' <<'EOF'
type Main = machine dependent module
    const value := 1
    converter Recode(UnsignedInt) returns value
end Main
EOF
check_reference 6.5 'converter source and target must have the same size' <<'EOF'
type Main = machine dependent module
    converter Narrow(UnsignedInt) returns Char
end Main
EOF
check_reference 6.5 'converter source and target must have the same size' <<'EOF'
type Main = machine dependent module
    type Payload = module var value: UnsignedInt end Payload
    converter Narrow(Payload) returns Char
end Main
EOF
check_reference 6.5 'converter argument is outside the source type' <<'EOF'
type Main = machine dependent module
    type Small = 1 .. 3
    converter Recode(Small) returns UnsignedInt
    const invalid := Recode(4)
end Main
EOF
check_reference 6.5 'converter result is outside the target type' <<'EOF'
type Main = machine dependent module
    type Small = 1 .. 3
    converter Recode(UnsignedInt) returns Small
    const invalid := Recode(4)
end Main
EOF
check_reference 6.5 'converter with an implementation-dependent representation requires a machine-dependent enclosing module' <<'EOF'
type Main = module converter Recode(SignedInt) returns UnsignedInt end Main
EOF
check_reference 9.2.3.2 'for generator bounds must be constant' <<'EOF'
type Main = module
    initially begin var limit: SignedInt := 2 for index in 1 .. limit loop end loop end start
end Main
EOF
check_reference 9.2.3.2 'C generation requires a scalar index type generator' <<'EOF'
type Main = module
    initially begin for index in 1 loop end loop end start
end Main
EOF
check_reference 9.2.3.2 'for generator requires a bounded scalar index type' <<'EOF'
type Main = module
    initially begin for index in Integer loop end loop end start
end Main
EOF
check_reference 6 'ItsType requires a value, found a type' <<'EOF'
type Main = module type Invalid = SignedInt.ItsType end Main
EOF
check_unreferenced_machine_rule 'C generation requires a scalar index type generator' <<'EOF'
type Main = module
    initially begin for index in 1.0 loop end loop end start
end Main
EOF
check_unreferenced_machine_rule 'for generator requires a bounded scalar index type' <<'EOF'
type Main = module
    initially begin for index in Real loop end loop end start
end Main
EOF
check_unreferenced_machine_rule 'ItsType requires a named variable or constant' <<'EOF'
type Main = module
    function Value returns result: SignedInt = begin return(1) end Value
    type Invalid = Value.ItsType
end Main
EOF
check_reference 9.2.2.2 "case label is outside the selector's subrange" <<'EOF'
type Main = module
    initially begin var value: 1 .. 2 := 1 case value of 3 => end 3 end case end start
end Main
EOF
check_reference 9.2.2.2 'discriminating case requires a variant record value' <<'EOF'
type Main = module
    initially begin
        var original: array 1 .. 2 of SignedInt
        case const item := original of 1 => end 1 end case
    end start
end Main
EOF
check_reference 9.2.2.2 'discriminating case requires a variant record value' <<'EOF'
type Main = module
    type Plain = record var value: SignedInt end Plain
    initially imports (Plain) begin var original: Plain case var item bound to original of
        1 => end 1
    end case end start
end Main
EOF
check_reference 9.2.2.2 'case end marker does not match any opening label' <<'EOF'
type Main = module
    type Points = set of 1 .. 2
    initially imports (Points) begin case Points(1) of Points(1) => end (Points(2)) end case end start
end Main
EOF
check_reference 6.2.1 'String prototype requires one length argument' <<'EOF'
type Main = module var invalid: String end Main
EOF
check_reference 6.2.1 'String prototype requires exactly one length argument' <<'EOF'
type Main = module const invalid := String(1, 2).length end Main
EOF
check_reference 6.2.1 'String length must have type Integer' <<'EOF'
type Main = module var invalid: String(true) end Main
EOF
check_reference 6.2.1 "too many actual parameters for prototype 'String'" <<'EOF'
type Main = module var invalid: String(1, 2) end Main
EOF
check_reference 6.2.1 'String prototype requires one length argument' <<'EOF'
type Main = module const invalid := String.IndexType.first end Main
EOF
check_reference 6.2.1 'String literal length does not match the destination array' <<'EOF'
type Main = module type RecordValue = record var text: String(2) := 'abc' end RecordValue end Main
EOF
check_reference 6.2.1 'String literal requires a packed array indexed from 1 with unrestricted Char components' <<'EOF'
type Main = module type RecordValue = record var text: packed array 0 .. 1 of Char := 'ab' end RecordValue end Main
EOF
check_reference 6.2.1 'String literal requires a packed array indexed from 1 with unrestricted Char components' <<'EOF'
type Main = module type RecordValue = record var text: packed array 1 .. 2 of $A .. $Z := 'AB' end RecordValue end Main
EOF
check_reference 6.2.1 'String record field initializer requires a packed Char array' <<'EOF'
type Main = module type RecordValue = record var text: array 1 .. 2 of Char := 'ab' end RecordValue end Main
EOF
check_reference 6.2.6 'counted collections do not have a Free operation' <<'EOF'
type Main = module
    var cells: counted collection of SignedInt
    var pointer: ^cells
    procedure Bad = imports (var cells, var pointer) begin cells.Free(pointer) end Bad
end Main
EOF
check_reference 6.2.6 'refCount requires a counted or checkable collection' <<'EOF'
type Main = module
    var cells: collection of SignedInt
    var pointer: ^cells
    const invalid := pointer^.refCount
end Main
EOF
check_reference 6.2.6 'refCount requires an entire dynamic variable in a counted or checkable collection' <<'EOF'
type Main = module
    var cells: counted collection of SignedInt
    var pointer: ^cells
    const invalid := pointer.refCount
end Main
EOF
check_reference 6.2.6 'refCount requires an entire dynamic variable in a counted or checkable collection' <<'EOF'
type Main = module
    type Payload = record var value: SignedInt end Payload
    var cells: counted collection of Payload
    var pointer: ^cells
    const invalid := pointer^.value.refCount
end Main
EOF
check_reference 6.2.6 'collection components require a collection variable' <<'EOF'
type Main = module type Pool = collection of SignedInt const invalid := Pool.nil end Main
EOF
check_reference 6.1.2 "Integer has no component 'size'" <<'EOF'
type Main = module const invalid := Integer.size end Main
EOF
check_reference 6.1.2 'address component requires a StorageUnit variable' <<'EOF'
type Main = module var flag: Boolean const invalid := flag.address end Main
EOF
check_reference 6.2.6 'maximum reference count requires a manifest UnsignedInt constant' <<'EOF'
type Main = module var cells: counted true collection of SignedInt end Main
EOF
check_reference 6.2.6 'maximum reference count requires a manifest UnsignedInt constant' <<'EOF'
type Main = module
    function Limit returns result: UnsignedInt = begin return (2) end Limit
    var cells: counted Limit collection of SignedInt
end Main
EOF
check_reference 6.2.3.1 "component 'hidden' is not visible for re-export" <<'EOF'
type Original = module exports (RecordValue with (value))
    type RecordValue = record var value, hidden: SignedInt end RecordValue
end Original
type Main = module imports (Original) exports (Alias with (hidden))
    type Alias = Original.RecordValue
end Main
EOF
check_reference 6.2.3.1 "unknown component 'missing' in export with list" <<'EOF'
type Main = module exports (RecordValue with (missing))
    type RecordValue = record var value: SignedInt end RecordValue
end Main
EOF
check_reference 6.2.3.1 "export with list requires a type component, found 'value'" <<'EOF'
type Main = module exports (RecordValue with (value with (missing)))
    type RecordValue = record var value: SignedInt end RecordValue
end Main
EOF
check_reference 6.2.3.1 "export with list requires a type component, found 'value'" <<'EOF'
type Main = module exports (value with (missing)) const value := 1 end Main
EOF
check_reference 6.2.3.1 'pointer dereference is not exported through this type' <<'EOF'
type Library = module exports (Payload with (value), Link, var cells, var pointer)
    type Payload = record var value: SignedInt end Payload
    var cells: collection of Payload
    type Link = ^cells
    var pointer: Link
end Library
type Main = module imports (Library)
    var owner: Library
    initially imports (owner) begin const invalid := owner.pointer^.value end start
end Main
EOF
check_reference 6.2.3.1 'array type does not export IndexType required for subscripting' <<'EOF'
type Library = module exports (Items, var values)
    type Items = array 1 .. 2 of SignedInt
    var values: Items
end Library
type Main = module imports (Library)
    var owner: Library
    initially imports (owner) begin const invalid := owner.values(1) end start
end Main
EOF
check_reference 6.2.3.1 'array type does not export IndexType required for subscripting' <<'EOF'
type Library = module exports (Items, Read)
    type Items = array 1 .. 2 of SignedInt
    function Read(seed: Integer) returns result: Items = imports (Items) begin
        result(1) := seed result(2) := seed
    end Read
end Library
type Main = module imports (Library)
    initially imports (Library) begin const invalid := Library.Read(1)(1) end start
end Main
EOF
check_reference 6.2.3.1 'module type does not export assignment in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    initially imports (Value) begin var first, second: Value first := second end start
end Main
EOF
check_reference 6.2.3.1 'module type does not export equality in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    initially imports (Value) begin var first, second: Value const invalid := first = second end start
end Main
EOF
check_reference 6.2.3.1 'module constant type does not export assignment in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    initially imports (Value) begin var original: Value const invalid := original end start
end Main
EOF
check_reference 6.2.3.1 'module value parameter type does not export assignment in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    procedure Use(item: Value) = imports (Value) begin end Use
end Main
EOF
check_reference 6.2.3.1 'module result type does not export assignment in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    function Build returns result: Value = imports (Value) begin end Build
end Main
EOF
check_reference 6.2.3.1 'module result component type does not export assignment' <<'EOF'
type Value = module var data: SignedInt end Value
type Container = module imports (Value) exports (:=) var child: Value end Container
type Main = module imports (Container)
    function Build(seed: Integer) returns result: Container = imports (Container) begin end Build
    initially imports (Build) begin Build(1) end start
end Main
EOF
check_reference 6.2.3.1 'module constant component type does not export assignment' <<'EOF'
type Value = module var data: SignedInt end Value
type Container = module imports (Value) exports (:=) var child: Value end Container
type Main = module imports (Container)
    initially imports (Container) begin var original: Container const invalid := original end start
end Main
EOF
check_reference 6.2.3.1 'module value parameter type does not export assignment in this scope' <<'EOF'
type Library = module exports (Value, Use)
    type Value = module exports (:=) var data: SignedInt end Value
    procedure Use(item: Value) = imports (Value) begin end Use
end Library
type Main = module imports (Library)
    var original: Library.Value
    initially imports (Library, original) begin Library.Use(original) end start
end Main
EOF
check_reference 6.2.3.1 'module component type does not export assignment' <<'EOF'
type Value = module var data: SignedInt end Value
type Container = module imports (Value) exports (:=, =) var child: Value end Container
type Main = module imports (Container)
    initially imports (Container) begin var first, second: Container first := second end start
end Main
EOF
check_reference 6.2.3.1 'module component type does not export equality' <<'EOF'
type Value = module var data: SignedInt end Value
type Container = module imports (Value) exports (:=, =) var child: Value end Container
type Main = module imports (Container)
    initially imports (Container) begin var first, second: Container const invalid := first = second end start
end Main
EOF
check_reference 6.2.3.1 'module array element type does not export assignment in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    initially imports (Value) begin
        var first, second: array 1 .. 2 of Value
        first := second
    end start
end Main
EOF
check_reference 6.2.3.1 'module array element type does not export equality in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    initially imports (Value) begin
        var first, second: array 1 .. 2 of Value
        const invalid := first = second
    end start
end Main
EOF
check_reference 6.2.3.1 'module record component type does not export assignment in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    type Payload = record var child: Value end Payload
    initially imports (Payload) begin var first, second: Payload first := second end start
end Main
EOF
check_reference 6.2.3.1 'module record component type does not export equality in this scope' <<'EOF'
type Value = module var data: SignedInt end Value
type Main = module imports (Value)
    type Payload = record var child: Value end Payload
    initially imports (Payload) begin var first, second: Payload const invalid := first = second end start
end Main
EOF
check_reference 7.3.1 "duplicate declaration of 'item'" <<'EOF'
type Main = module
    const item := 1
    const item := 2
end Main
EOF
check_reference 7.3.3 'an explicit import is required' <<'EOF'
type Main = module
    var number: SignedInt := 0
    procedure Change = begin number := 1 end Change
end Main
EOF
check_reference 7.3.2 'only implicitly imported' <<'EOF'
type Main = module
    var seed: SignedInt := 3
    function Read returns result: SignedInt = imports (seed) begin return (seed) end Read
    procedure Use = imports (Read) begin const value := seed end Use
end Main
EOF
check_reference 6.2.3.2 'must not be used directly in a module definition' <<'EOF'
type Main = module
    var seed: SignedInt := 3
    type Hidden = module
        imports (seed)
        var value: SignedInt := seed
    end Hidden
end Main
EOF
check_reference 11 'a function must not have var or readonly parameters' <<'EOF'
type Main = module
    function Change(var value: SignedInt) returns result: SignedInt = begin return (0) end Change
end Main
EOF
check_reference 6.1.1 'enumerated type requires at least two values' <<'EOF'
type Main = module
    type Singleton = (only)
end Main
EOF
check_reference 6.3 "prototype 'Box' requires actual parameters" <<'EOF'
type Main = module
    type Box(n: Integer) = record var count: SignedInt := 0 end Box
    var value: Box
end Main
EOF
check_reference 9.1.1 'assignment target is a constant' <<'EOF'
type Main = module
    initially begin const value := 1 value := 2 end start
end Main
EOF
check_reference 7.4 'var binding requires a writable variable' <<'EOF'
type Main = module
    initially begin const value := 1 bind (var alias to value) end start
end Main
EOF
check_reference 7.4 'var argument requires a writable variable' <<'EOF'
type Main = module
    procedure Change(var value: SignedInt) = begin value := 1 end Change
    initially imports (Change) begin Change(1) end start
end Main
EOF
check_reference 7.4 'bound variables overlap' <<'EOF'
type Main = module
    initially begin
        var value: SignedInt := 0
        begin bind (var first to value, var second to value) end
    end start
end Main
EOF
check_reference 7.4 'reference arguments overlap' \
    < tests/cases/modules/module-instances-same-field-reference-alias-2d2f3fbf.euc
check_reference 7.4 'reference arguments overlap' \
    < tests/cases/modules/module-binding-same-instance-element-references-94a1c4fb.euc
check_reference 6.2.6 "collection variable has no component 'size'" <<'EOF'
type Main = module
    var cells: collection of SignedInt
    initially imports(cells) begin const invalid := cells.size end start
end Main
EOF
check_reference 6.2.6 "collection variable has no component 'alignment'" <<'EOF'
type Main = module
    var cells: collection of SignedInt
    initially imports(cells) begin const invalid := cells.alignment end start
end Main
EOF
check_reference 6.2.2 'record constant with an any tag requires a default variant or a typed record value' <<'EOF'
type Main = module
    type Choice(tag: Boolean) = record case tag of
        false => var number: SignedInt end false
        true => var number: SignedInt end true
    end case end Choice
    const invalid: Choice(any) := (1)
end Main
EOF
check_reference 7.3.3 'invalid import binding condition' <<'EOF'
type Main = module
    const value := 1
    procedure Use = imports (var value) begin end Use
end Main
EOF
check_reference 6.2.3.1 'invalid export binding condition' <<'EOF'
type Main = module
    exports (const value)
    var value: SignedInt := 0
end Main
EOF
check_reference 9.1.3 'return with a value requires a function result declaration' <<'EOF'
type Main = module
    procedure Leave = begin return (1) end Leave
end Main
EOF
check_reference 9.1.3 'exit requires an enclosing loop' <<'EOF'
type Main = module
    initially begin exit end start
end Main
EOF
check_reference 9.2.2.1 'if condition requires Boolean' <<'EOF'
type Main = module
    initially begin if 1 then end if end start
end Main
EOF
check_reference 9.1.4 'assertion condition requires Boolean' <<'EOF'
type Main = module
    initially begin assert (1) end start
end Main
EOF
check_reference 9.1.3 'return condition requires Boolean' <<'EOF'
type Main = module
    procedure Leave = begin return when 1 end Leave
end Main
EOF
check_reference 9.1.3 'exit condition requires Boolean' <<'EOF'
type Main = module
    initially begin loop exit when 1 end loop end start
end Main
EOF
check_reference 9.2.2.2 'case end marker does not match any opening label' <<'EOF'
type Main = module
    initially begin case 1 of 1 => end 2 end case end start
end Main
EOF
check_reference 9.2.2.2 'case labels overlap' <<'EOF'
type Main = module
    initially begin case 1 of 1 .. 2 => end 1 2 .. 3 => end 2 end case end start
end Main
EOF
check_reference 9.2.2.2 'case label must be manifest' <<'EOF'
type Main = module
    initially begin
        var label: SignedInt := 1
        case 1 of label => end 1 end case
    end start
end Main
EOF
check_reference 9.2.3.2 'set generator requires a set value, found a type' <<'EOF'
type Main = module
    type Points = set of 1 .. 3
    initially imports (Points) begin for item in Points loop end loop end start
end Main
EOF
check_reference 9.2.3.2 "module generator requires a variable component 'value'" <<'EOF'
type Main = module
    type Generator = module
        exports (var stop, Next)
        var stop: Boolean := true
        procedure Next = begin end Next
    end Generator
    initially imports (Generator) begin for item in Generator loop end loop end start
end Main
EOF
check_reference 7.2.1 'array access requires exactly one index' <<'EOF'
type Main = module
    initially begin var values: array 1 .. 2 of SignedInt const invalid := values(1, 2) end start
end Main
EOF
check_reference 7.2.1 'array index requires Integer; found Boolean' <<'EOF'
type Main = module
    initially begin var values: array 1 .. 2 of SignedInt const invalid := values(true) end start
end Main
EOF
check_reference 7.2.1 'constant array index is outside the declared bounds' <<'EOF'
type Main = module
    const values: array 1 .. 2 of SignedInt := (10, 20)
    const invalid := values(3)
end Main
EOF
check_reference 7.2.2 "unknown component 'missing'" <<'EOF'
type Main = module
    type Payload = record var value: SignedInt end Payload
    var item: Payload
    const invalid := item.missing
end Main
EOF
check_reference 7.2.2 "variable component 'value' requires a value of the type" <<'EOF'
type Main = module
    type Payload = record var value: SignedInt end Payload
    const invalid := Payload.value
end Main
EOF
check_reference 6.2.3.1 "component 'value' is not exported through this type" <<'EOF'
type Main = module
    type Box = module var value: SignedInt end Box
    var item: Box
    const invalid := item.value
end Main
EOF
check_reference 7.2.3 'dereference requires a pointer value' <<'EOF'
type Main = module
    initially begin var value: SignedInt := 1 const invalid := value^ end start
end Main
EOF
check_reference 7.2.3 'collection index requires pointers into the same collection' <<'EOF'
type Main = module
    initially begin
        var first: collection of SignedInt
        var second: collection of SignedInt
        var pointer: ^second
        const invalid := first(pointer)
    end start
end Main
EOF
check_reference 6.2.6 'pointer type requires a collection variable' <<'EOF'
type Main = module type Invalid = ^SignedInt end Main
EOF
check_reference 6.2.6 'array component type must not be a collection' <<'EOF'
type Main = module type Invalid = array 1 .. 2 of collection of SignedInt end Main
EOF
check_reference 6.2.6 'record component type must not be a collection' <<'EOF'
type Main = module type Invalid = record var cells: collection of SignedInt end Invalid end Main
EOF
check_reference 6.2.6 'collections cannot be assigned' <<'EOF'
type Main = module
    initially begin var first: collection of SignedInt var second: collection of SignedInt first := second end start
end Main
EOF
check_reference 6.2.6 'Free in a checked scope requires a checkable collection' <<'EOF'
type Main = module
    imports (var systemZone)
    initially imports (var systemZone) begin
        var cells: collection of SignedInt
        var pointer: ^cells := cells.nil
        cells.Free(pointer)
    end start
end Main
EOF
check_reference 6 "forward declaration of 'Missing' has no definition" <<'EOF'
type Main = module type Missing = forward end Main
EOF
check_reference 6 "identifier 'Second' is used before its declaration" <<'EOF'
type Main = module type First = Second type Second = SignedInt end Main
EOF
check_reference 6 "incomplete type 'Future' may only be used as the object type of a collection" <<'EOF'
type Main = module
    type Future = forward
    var item: Future
    type Future = SignedInt
end Main
EOF
check_reference 6 "type definition must not call function 'Value' because it imports variable 'seed'" <<'EOF'
type Main = module
    var seed: SignedInt := 3
    function Value(n: Integer) returns result: SignedInt = imports (seed) begin return (seed) end Value
    type Limit = 1 .. Value(1)
end Main
EOF
check_reference 6.2.3 "closing name 'Other' does not match type 'Main'" <<'EOF'
type Main = module end Other
EOF
check_reference 6.2.2 "closing name 'Other' does not match type 'Payload'" <<'EOF'
type Main = module type Payload = record var value: SignedInt end Other end Main
EOF
check_reference 10 "closing name 'Other' does not match procedure 'Act'" <<'EOF'
type Main = module procedure Act = begin end Other end Main
EOF
check_reference 10 "forward declaration of 'Act' has no definition" <<'EOF'
type Main = module procedure Act = forward end Main
EOF
check_reference 10 "parameters for 'Act' must appear in the forward declaration" <<'EOF'
type Main = module
    procedure Act(n: SignedInt) = forward
    procedure Act(n: SignedInt) = begin end Act
end Main
EOF
check_reference 10 'an inline routine must not have a forward body' <<'EOF'
type Main = module
    inline procedure Act = forward
    procedure Act = begin end Act
end Main
EOF
check_reference 10 "inline routine 'Act' must not import its own name" <<'EOF'
type Main = module inline procedure Act = imports (Act) begin end Act end Main
EOF
check_reference 7.3 'a variable must not be declared pervasive' <<'EOF'
type Main = module pervasive var value: SignedInt end Main
EOF
check_reference 7.3 'a pervasive definition must not explicitly import identifiers' <<'EOF'
type Main = module
    const seed := 1
    pervasive procedure Act = imports (seed) begin end Act
end Main
EOF
check_reference 6.2.3.1 "exported identifier 'Missing' is not a local module component" <<'EOF'
type Main = module exports (Missing) end Main
EOF
check_reference 8.1.1 "operator '*' requires Integer operands" <<'EOF'
type Main = module const invalid := true * 2 end Main
EOF
check_reference 8.1.1 'division by zero in constant expression' <<'EOF'
type Main = module const invalid := 1 div 0 end Main
EOF
check_reference 8.1.2 "operator '+' requires Integer operands" <<'EOF'
type Main = module const invalid := true + 2 end Main
EOF
check_reference 8.1.2 "operator 'xor' requires set operands" <<'EOF'
type Main = module const invalid := 1 xor 2 end Main
EOF
check_reference 8.1.2 "operator '-' requires Integer operands" <<'EOF'
type Main = module const invalid := -true end Main
EOF
check_reference 8.1.2 "operator '+' requires values of the same set type" <<'EOF'
type Main = module
    type Left = set of 1 .. 3
    type Right = set of 1 .. 4
    const invalid := Left() + Right()
end Main
EOF
check_reference 8.1.3 'comparison requires compatible values' <<'EOF'
type Main = module const invalid := 1 = true end Main
EOF
check_reference 8.1.3 'membership requires a set value or an index type' <<'EOF'
type Main = module const invalid := 1 in 2 end Main
EOF
check_reference 8.1.3 "operator '<' is not defined for sets" <<'EOF'
type Main = module
    type Points = set of 1 .. 3
    const invalid := Points() < Points()
end Main
EOF
check_reference 8.1.3 'pointer comparison requires' <<'EOF'
type Main = module
    var cells: collection of SignedInt
    var pointer: ^cells
    const invalid := pointer < pointer
end Main
EOF
check_reference 8.1.4 "operator 'not' requires Boolean operands" <<'EOF'
type Main = module const invalid := not 1 end Main
EOF
check_reference 8.1.4 "operator 'and' requires Boolean operands" <<'EOF'
type Main = module const invalid := true and 2 end Main
EOF
check_reference 6.3 "too few actual parameters for prototype 'Box'" <<'EOF'
type Main = module
    type Box(a, b: Integer) = record var value: SignedInt end Box
    var item: Box(1)
end Main
EOF
check_reference 6.3 "too many actual parameters for prototype 'Box'" <<'EOF'
type Main = module
    type Box(n: Integer) = record var value: SignedInt end Box
    var item: Box(1, 2)
end Main
EOF
check_reference 6.3 "actual parameter 'n' of prototype 'Narrow' must be a constant expression" <<'EOF'
type Main = module
    type Narrow(n: Integer) = 0 .. n
    type Payload = record var limit: SignedInt var value: Narrow(limit) end Payload
end Main
EOF
check_reference 6.2.5 'set base requires a finite simple type other than StorageUnit' <<'EOF'
type Main = machine dependent module
    type Invalid = set of StorageUnit
end Main
EOF
check_reference 6.2.5 'set base type must be manifest' <<'EOF'
type Main = module
    var input: SignedInt := 3
    const limit := input
    type Narrow = 1 .. limit
    type Invalid = set of Narrow
end Main
EOF
check_reference 8 'set element is outside the base type range' <<'EOF'
type Main = module
    type Points = set of 1 .. 3
    const invalid := Points(4)
end Main
EOF
check_reference 9.1.2 "routine 'Use' expects 1 argument, found 2" <<'EOF'
type Main = module
    procedure Use(n: SignedInt) = begin end Use
    initially imports (Use) begin Use(1, 2) end start
end Main
EOF
check_reference 9.1.2 "argument for parameter 'n' requires Integer; found Boolean" <<'EOF'
type Main = module
    procedure Use(n: SignedInt) = begin end Use
    initially imports (Use) begin Use(true) end start
end Main
EOF
check_reference 8.2 "routine 'Value' expects 1 argument, found 2" <<'EOF'
type Main = module
    function Value(n: SignedInt) returns result: SignedInt = begin return (n) end Value
    initially imports (Value) begin const item := Value(1, 2) end start
end Main
EOF
check_reference 7.4 'reference parameter requires identical scalar types' <<'EOF'
type Main = module
    type Input = 1 .. 3
    type Output = 1 .. 4
    procedure Change(var value: Output) = begin end Change
    initially imports (Input, Change) begin var item: Input := 1 Change(item) end start
end Main
EOF
check_reference 6.1.3 'subrange bounds must be values of the same simple type' <<'EOF'
type Main = module
    type Invalid = true .. 2
end Main
EOF
check_reference 6.1.3 'subrange upper bound of a record component must be manifest' <<'EOF'
type Main = module
    var input: SignedInt := 3
    const limit := input
    type Narrow = 1 .. limit
    type Payload = record var value: Narrow end Payload
end Main
EOF
check_reference 6.2.1 'array index declaration requires a simple type' <<'EOF'
type Main = module
    type Index = record var value: SignedInt end Index
    type Invalid = array Index of SignedInt
end Main
EOF
check_reference 6.2.1 'array component declaration requires a type' <<'EOF'
type Main = module
    const capacity := 3
    type Invalid = array 1 .. 2 of capacity
end Main
EOF
check_reference 6.2.2 "variant labels do not cover tag value 'false'" <<'EOF'
type Main = module
    type Choice(flag: Boolean) = record
        case flag of true => var number: SignedInt end true end case
    end Choice
end Main
EOF
check_reference 6.2.2 'module type definition must not appear inside a record definition' <<'EOF'
type Main = module
    type Payload = record var nested: module end module end Payload
end Main
EOF
# Variant declarations share end-marker checking, but use the record section.
cat > "$work/variant.euc" <<'EOF'
type Main = module
    type Choice(flag: Boolean) = record
        case flag of
            true => var number: SignedInt := 0 end false
            false => var letter: Char := $? end false
        end case
    end Choice
end Main
EOF
result=0
"$compiler" --emit-c "$work/variant.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'case end marker does not match any opening label' "$work/err" > /dev/null
grep -F '[Report 6.2.2]' "$work/err" > /dev/null
if grep -F '[Report 9.2.2.2]' "$work/err"; then exit 1; fi
cat > "$work/machine-closing.euc" <<'EOF'
type Main = machine dependent module
    type Hardware = machine dependent record var value(at 0): UnsignedInt end Other
end Main
EOF
result=0
"$compiler" --emit-c "$work/machine-closing.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F "closing name 'Other' does not match type 'Hardware'" "$work/err" > /dev/null
if grep -F '[Report 6.2.2]' "$work/err"; then exit 1; fi
cat > "$work/builtin-field.euc" <<'EOF'
type Main = module
    imports (RealMath)
    type Math = RealMath
    initially imports (Math) begin const invalid := Math.Missing end start
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/builtin-field.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F "component 'Missing' is not exported through this type" "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/native-limit.euc" <<'EOF'
type Main = module
    type Unbounded = array Integer of SignedInt
end Main
EOF
result=0
"$compiler" --emit-c "$work/native-limit.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'array index type requires a finite Integer subrange' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/integer-limit.euc" <<'EOF'
type Main = module const invalid := 18446744073709551615 + 1 end Main
EOF
result=0
"$compiler" --emit-c "$work/integer-limit.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'constant arithmetic exceeds the 64-bit target range' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/integer-membership.euc" <<'EOF'
type Main = module const invalid := 1 in Integer end Main
EOF
result=0
"$compiler" --emit-c "$work/integer-membership.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'range membership requires a compatible simple value and a finite index type' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/builtin-io-rights.euc" <<'EOF'
type Main = module imports (IO)
    initially imports (IO) begin IO.WriteLn(1) end start
end Main
EOF
result=0
"$compiler" --emit-c "$work/builtin-io-rights.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'requires writable access; import var IO in this scope' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/unbounded-set-element.euc" <<'EOF'
type Main = module type Points = set of 1 .. 3 const invalid := Points(Integer) end Main
EOF
result=0
"$compiler" --emit-c "$work/unbounded-set-element.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'set element type requires a finite simple type [Report 8]' "$work/err" > /dev/null
cat > "$work/real-set-element.euc" <<'EOF'
type Main = module type Points = set of 1 .. 3 const invalid := Points(1.0) end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-set-element.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'set element requires a value or simple type compatible with the base type' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-converter-arity.euc" <<'EOF'
type Main = machine dependent module
    converter Recode(Real) returns UnsignedInt
    const invalid := Recode(1.0, 2.0)
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-converter-arity.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F "converter 'Recode' expects 1 argument, found 2" "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-converter-argument.euc" <<'EOF'
type Main = machine dependent module
    converter Recode(SignedInt) returns UnsignedInt
    const invalid := Recode(1.0)
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-converter-argument.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'convert Real and integer values explicitly' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/string-profile-range.euc" <<'EOF'
type Main = module var invalid: String(-1) end Main
EOF
result=0
"$compiler" --emit-c "$work/string-profile-range.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'String length must be in the range 0..9223372036854775807' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-string-length.euc" <<'EOF'
type Main = module var invalid: String(1.0) end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-string-length.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'String length must have type Integer' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/empty-string.euc" <<'EOF'
type Main = module const empty: String(0) := '' end Main
EOF
"$compiler" --emit-c "$work/empty-string.euc" -o "$work/empty.c" > "$work/out" 2> "$work/err"
test -s "$work/empty.c"
test ! -s "$work/out"
test ! -s "$work/err"
cat > "$work/real-string-target.euc" <<'EOF'
type Main = module type RecordValue = record var values: array 1 .. 2 of Real := 'ab' end RecordValue end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-string-target.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'String record field initializer requires a packed Char array' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/native-count-limit.euc" <<'EOF'
type Main = module var cells: counted (18446744073709551615 + 1) collection of SignedInt end Main
EOF
result=0
"$compiler" --emit-c "$work/native-count-limit.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'constant arithmetic exceeds the 64-bit target range' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-count-limit.euc" <<'EOF'
type Main = module var cells: counted 1.0 collection of SignedInt end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-count-limit.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'maximum reference count requires a manifest UnsignedInt constant' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-refcount.euc" <<'EOF'
type Main = module imports (RealMath)
    type Math = RealMath
    const invalid := Math.refCount
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-refcount.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'refCount requires an entire dynamic variable' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-address.euc" <<'EOF'
type Main = module var value: Real := 0.0 const invalid := value.address end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-address.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'address component requires a StorageUnit variable' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-reexport.euc" <<'EOF'
type Main = module imports (RealMath) exports (Math with (Missing)) type Math = RealMath end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-reexport.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F "component 'Missing' is not visible for re-export" "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/exported-index.euc" <<'EOF'
type Library = module exports (Items with (IndexType), var values)
    type Items = array 1 .. 2 of SignedInt
    var values: Items
    initially imports (var values) begin values(1) := 1 values(2) := 2 end start
end Library
type Main = module imports (Library)
    var owner: Library
    initially imports (owner) begin const value := owner.values(1) end start
end Main
EOF
"$compiler" --emit-c "$work/exported-index.euc" -o "$work/exported-index.c" > "$work/out" 2> "$work/err"
test -s "$work/exported-index.c"
test ! -s "$work/out"
test ! -s "$work/err"
cat > "$work/finalizer-copy.euc" <<'EOF'
type Final = module finally begin end finish end Final
type Container = module imports (Final) exports (:=) var child: Final end Container
type Main = module imports (Container)
    type Payload = record var child: Container end Payload
    initially imports (Payload) begin var first, second: Payload first := second end start
end Main
EOF
result=0
"$compiler" --emit-c "$work/finalizer-copy.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'module record component type does not export assignment in this scope' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/module-rights.euc" <<'EOF'
type Value = module exports (:=, =) var data: SignedInt := 1 end Value
type Main = module imports (Value)
    initially imports (Value) begin var first, second: Value first := second assert (first = second) end start
end Main
EOF
"$compiler" --emit-c "$work/module-rights.euc" -o "$work/module-rights.c" > "$work/out" 2> "$work/err"
test -s "$work/module-rights.c"
test ! -s "$work/out"
test ! -s "$work/err"
cat > "$work/real-return.euc" <<'EOF'
type Main = module
    function Value returns result: SignedInt = begin return (1.0) end Value
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-return.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'convert Real and integer values explicitly' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-module-assignment.euc" <<'EOF'
type Main = module
    type Item = module end Item
    initially imports (Item) begin
        var target: Real := 0.0
        var source: Item
        target := source
    end start
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-module-assignment.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'module assignment requires two module values' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-opaque.euc" <<'EOF'
type Library = module exports (T with (:=)) type T = Real end Library
type Main = module imports (Library)
    var target: Library.T
    var source: Real := 1.0
    initially imports (var target, source) begin target := source end start
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-opaque.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'scalar value requires the same opaque type' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-assignment.euc" <<'EOF'
type Main = module
    initially begin var target: SignedInt := 0 target := 1.0 end start
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-assignment.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'convert Real and integer values explicitly' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-constant.euc" <<'EOF'
type Main = module const invalid: SignedInt := 1.0 end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-constant.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'convert Real and integer values explicitly' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-scalar.euc" <<'EOF'
type Main = module const invalid := Abs(1.0) end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-scalar.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F "argument 1 of standard function 'Abs' requires an Integer value" "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/character-scalar.euc" <<'EOF'
type Main = module const invalid := Chr(-1) end Main
EOF
result=0
"$compiler" --emit-c "$work/character-scalar.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F "standard function 'Chr': ordinal must not be negative" "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-literal.euc" <<'EOF'
type Main = module const invalid := 1.0e+ end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-literal.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'expected digits in real exponent' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-operator.euc" <<'EOF'
type Main = module const invalid := 1.0 div 2.0 end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-operator.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real.euc" <<'EOF'
type Main = module
    imports (RealMath)
    initially imports (RealMath) begin const value := RealMath.Sqrt(1.0, 2.0) end start
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F "routine 'Sqrt' expects 1 argument, found 2" "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-argument.euc" <<'EOF'
type Main = module
    function Value(n: Real) returns result: Real = begin return (n) end Value
    initially imports (Value) begin const item := Value(1) end start
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-argument.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'convert Real and integer values explicitly' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-range.euc" <<'EOF'
type Main = module
    type Invalid = 1.0 .. 2.0
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-range.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'subrange bounds require ordered simple values' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
cat > "$work/real-condition.euc" <<'EOF'
type Main = module
    initially begin if 1.0 then end if end start
end Main
EOF
result=0
"$compiler" --enable-real --emit-c "$work/real-condition.euc" -o "$work/output.c" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 1
grep -F 'convert Real and integer values explicitly' "$work/err" > /dev/null
if grep -F '[Report ' "$work/err"; then exit 1; fi
result=0
"$compiler" "$work/missing.euc" > "$work/out" 2> "$work/err" || result=$?
test "$result" -eq 2
if grep -F '[Report ' "$work/err"; then exit 1; fi
