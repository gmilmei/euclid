#include "semantic.h"
#include <stdlib.h>
#include <string.h>

typedef struct Test { const char *name, *source; bool valid; } Test;
static const Test tests[] = {
    {"nested result signature type", "type Main = module type ScalarKind = SignedInt "
        "function Create returns result: record var number: ScalarKind end record = "
        "begin result.number := 7 end Create end Main", true},
    {"nested parameter signature type", "type Main = module type ScalarKind = SignedInt "
        "procedure Inspect(input: record var number: ScalarKind end record) = begin end Inspect end Main", true},
    {"nested signature keeps module imports", "type Main = module type ScalarKind = SignedInt "
        "function Create returns result: module var number: ScalarKind end module = begin end Create end Main", false},

    {"formal self type", "type Main = module procedure Inspect(width: 1 .. width) = "
        "begin end Inspect end Main", false},
    {"formal shared type", "type Main = module procedure Inspect(first, width: 1 .. first) = "
        "begin end Inspect end Main", false},
    {"formal nested type", "type Main = module procedure Inspect(width: record "
        "const limit := width end record) = begin end Inspect end Main", false},
    {"formal previous group", "type Main = module procedure Inspect(width: Integer, "
        "readonly data: array 1 .. width of SignedInt) = begin "
        "assert(width >= 0) end Inspect end Main", true},

    {"record BaseType is not a set component", "type Main = module "
        "type TestR = record end TestR type Bad = TestR.BaseType end Main", false},
    {"array BaseType is not a set component", "type Main = module "
        "type TestA = array 1 .. 2 of Char type Bad = TestA.BaseType end Main", false},
    {"record explicit BaseType field", "type Main = module "
        "type TestR = record var BaseType: SignedInt end TestR var r: TestR "
        "const value := r.BaseType end Main", true},
    {"set value base export", "type Library = module exports (TestS with (BaseType)) "
        "type TestS = set of Boolean end Library type Main = module imports (Library) "
        "var value: Library.TestS type TestB = value.ItsType.BaseType end Main", true},
    {"set ItsType preserves opaque base", "type Library = module exports (TestS) "
        "type TestS = set of Boolean end Library type Main = module imports (Library) "
        "var value: Library.TestS type TestB = value.ItsType.BaseType end Main", false},
    {"set ItsType needs value", "type Main = module type TestS = set of Boolean "
        "type Bad = TestS.ItsType end Main", false},
    {"set base export", "type Library = module exports (TestS with (BaseType)) "
        "type TestS = set of Boolean end Library type Main = module imports (Library) "
        "type TestB = Library.TestS.BaseType end Main", true},
    {"opaque set hidden base", "type Library = module exports (TestS) "
        "type TestS = set of Boolean end Library type Main = module imports (Library) "
        "type TestB = Library.TestS.BaseType end Main", false},

    {"opaque array element fields", "type BoxKind = module "
        "exports (TestA with (IndexType, ComponentType with (var value))) "
        "type TestR = record var value: SignedInt end TestR type TestA = array 1 .. 2 of TestR end BoxKind "
        "type Main = module imports (BoxKind) var box: BoxKind var a: box.TestA "
        "const n := a(1).value end Main", true},
    {"opaque array hidden subscript", "type BoxKind = module exports (TestA) "
        "type TestA = array 1 .. 2 of SignedInt end BoxKind "
        "type Main = module imports (BoxKind) var box: BoxKind var a: box.TestA "
        "const n := a(1) end Main", false},
    {"opaque array hidden element field", "type BoxKind = module exports (TestA with (IndexType)) "
        "type TestR = record var value: SignedInt end TestR type TestA = array 1 .. 2 of TestR end BoxKind "
        "type Main = module imports (BoxKind) var box: BoxKind var a: box.TestA "
        "const n := a(1).value end Main", false},
    {"opaque array hidden module method", "type Cell = module exports (Read) "
        "function Read returns r: SignedInt = begin return (42) end Read end Cell "
        "type BoxKind = module imports (Cell) exports (TestA with (IndexType, ComponentType)) "
        "type TestA = array 1 .. 2 of Cell end BoxKind "
        "type Main = module imports (BoxKind) var box: BoxKind var a: box.TestA "
        "const n := a(1).Read end Main", false},
    {"record component private implementation alias", "type BoxKind = module "
        "exports (Item with (var value)) type Payload = record "
        "var value: SignedInt var hidden: SignedInt end Payload "
        "var data: array 1 .. 0 of Payload type Item = data.ComponentType end BoxKind "
        "type M = module imports (BoxKind) var box: BoxKind var value: box.Item "
        "const n := value.value end M", true},
    {"record component hidden field", "type BoxKind = module "
        "exports (Item with (var value)) type Payload = record "
        "var value: SignedInt var hidden: SignedInt end Payload "
        "var data: array 1 .. 0 of Payload type Item = data.ComponentType end BoxKind "
        "type M = module imports (BoxKind) var box: BoxKind var value: box.Item "
        "const n := value.hidden end M", false},
    {"record component readonly field", "type BoxKind = module "
        "exports (Item with (value)) type Payload = record var value: SignedInt end Payload "
        "var data: array 1 .. 0 of Payload type Item = data.ComponentType end BoxKind "
        "type M = module imports (BoxKind) var box: BoxKind procedure p = imports (box) begin "
        "var value: box.Item value.value := 42 end p end M", false},
    {"opaque alias selected dependency", "type TestA = module exports (TestR with (value)) "
        "type TestR = record var value: SignedInt var hidden: SignedInt end TestR end TestA "
        "type TestB = module imports (TestA) exports (TestT with (value)) type TestT = TestA.TestR end TestB "
        "type M = module imports (TestB) var box: TestB var value: box.TestT const n := value.value end M", true},
    {"opaque alias cannot expose selected dependency", "type TestA = module exports (TestR with (value)) "
        "type TestR = record var value: SignedInt var hidden: SignedInt end TestR end TestA "
        "type TestB = module imports (TestA) exports (TestT with (hidden)) type TestT = TestA.TestR end TestB "
        "type M = module imports (TestB) var box: TestB var value: box.TestT const n := value.hidden end M", false},
    {"record component rejects index type", "type M = module "
        "type TestR = record var value: SignedInt end TestR var data: array 1 .. 0 of TestR "
        "type Bad = data.ComponentType.IndexType end M", false},
    {"standard types", "type TestI = Integer type TestB = Boolean type TestC = Char "
        "type TestS = StorageUnit type TestA = AddressType", true},
    {"booleans", "type M = module const a := true const b := false end M", true},
    {"unknown", "type TestT = Missing", false},
    {"case sensitive", "type TestT = integer", false},
    {"local names", "type M = module const n := 1 var x: SignedInt := n "
        "procedure p(var y: SignedInt) = begin y := 2 end p end M", true},
    {"open scope", "type M = module procedure p(x: Integer) = begin "
        "begin var y: SignedInt := x end end p end M", true},
    {"closed routine", "type M = module const n := 1 procedure p = "
        "begin var x: SignedInt := n end p end M", false},
    {"explicit routine import", "type M = module const n := 1 procedure p = "
        "imports (n) begin var x: SignedInt := n end p end M", true},
    {"closed module", "type TestT = SignedInt type M = module var x: TestT end M", false},
    {"module imports", "type TestT = SignedInt type M = module imports (TestT) "
        "var x: TestT end M", true},
    {"pervasive type", "type M = module pervasive type TestT = SignedInt "
        "procedure p = begin var x: TestT end p end M", true},
    {"imported pervasive", "type TestT = SignedInt type M = module imports (pervasive TestT) "
        "procedure p = begin var x: TestT end p end M", true},
    {"ignored thus", "type M = module imports () thus (DoesNotExist) end M", true},
    {"thus is not explicit", "type TestT = SignedInt type M = module "
        "imports () thus (TestT) var x: TestT end M", false},
    {"earlier declaration", "type TestT = TestU type TestU = SignedInt", false},
    {"ordinary later import", "type M = module procedure p = imports (q) "
        "begin q end p procedure q = begin end q end M", false},
    {"forward import", "type M = module procedure p = imports (forward q) forward "
        "procedure q = imports (p) begin p end q "
        "procedure p = begin q end p end M", true},
    {"recursive explicit", "type M = module procedure p = imports (p) "
        "begin p end p end M", true},
    {"recursive missing", "type M = module procedure p = begin p end p end M", false},
    {"pervasive recursive self import", "type M = module pervasive procedure p = "
        "imports (p) begin p end p end M", true},
    {"pervasive function self import", "type M = module pervasive function p "
        "returns result: SignedInt = imports (p) begin return (p) end p end M", true},
    {"pervasive forward self import", "type M = module pervasive procedure p = "
        "imports (p) forward procedure p = begin p end p end M", true},
    {"pervasive self import nested", "type M = module pervasive procedure p = imports (p) "
        "begin procedure q = begin p end q q end p end M", true},
    {"pervasive self before foreign import", "type M = module const x := 1 "
        "pervasive procedure p = imports (p, x) begin end p end M", false},
    {"pervasive self after foreign import", "type M = module const x := 1 "
        "pervasive procedure p = imports (x, p) begin end p end M", false},
    {"pervasive self and foreign import clause", "type M = module const x := 1 "
        "pervasive procedure p = imports (p); imports (x); begin end p end M", false},
    {"import pervasive recursive routine", "type M = module procedure p = imports (p) "
        "begin p end p procedure q = imports (pervasive p) begin end q end M", true},
    {"pervasive recursive missing", "type M = module pervasive procedure p = "
        "begin p end p end M", false},
    {"pervasive recursive nested missing", "type M = module pervasive procedure p = "
        "begin procedure q = begin p end q q end p end M", false},
    {"pervasive recursive two nested missing", "type M = module pervasive procedure p = "
        "begin procedure q = begin procedure r = begin p end r r end q q end p end M", false},
    {"signature enclosing scope", "type M = module type TestI = SignedInt "
        "procedure p(x: TestI) = begin end p end M", true},
    {"signature implicit assertion", "type M = module type TestI = SignedInt "
        "procedure p(x: TestI) = pre (x in TestI) begin end p end M", true},
    {"signature implicit code", "type M = module type TestI = SignedInt "
        "procedure p(x: TestI) = begin var y: TestI end p end M", false},
    {"previous formal in signature", "type M = module "
        "type TestV(n: Integer) = array 1 .. n of SignedInt "
        "procedure p(n: Integer, x: TestV(n)) = begin end p end M", true},
    {"nested record formal dependencies stay local", "type M = module "
        "function make(n: Integer) returns r: record const tag := n end record = begin end make "
        "procedure use(n: Integer, value: record const tag := n end record) = begin end use "
        "procedure client = imports (make, use) begin use(21, make(21)) end client end M", true},
    {"nested record formal does not expose parameter", "type M = module "
        "procedure use(n: Integer, value: record const tag := n end record) = begin end use "
        "procedure client = imports (use) begin assert (n = 21) end client end M", false},
    {"nested record formal own constant dependency", "type M = module "
        "procedure use(n: Integer, value: record const tag := n var x: SignedInt := tag end record) = begin end use "
        "procedure client = imports (use) begin end client end M", true},
    {"bound prototype formal does not conflict", "type Outer = module exports (Inner) type Inner = module end Inner end Outer type "
        "Factory(k: Integer) = module imports (Outer) exports (Produce) function Produce returns "
        "r: Outer = imports (k) begin end Produce end Factory type M = module imports (Factory) "
        "const k := 21 type Fixed = Factory(k) type Selected = Fixed.Produce.Inner function Make "
        "returns r: Selected = begin end Make end M ", true},
    {"bound prototype formal stays qualified", "type Outer = module exports (Inner) type Inner = module end Inner end Outer type "
        "Factory(k: Integer) = module imports (Outer) exports (Produce) function Produce returns "
        "r: Outer = imports (k) begin end Produce end Factory type M = module imports (Factory) "
        "const seed := 21 type Fixed = Factory(seed) type Selected = Fixed.Produce.Inner function "
        "Make returns r: Selected = pre (k = 21) begin end Make end M ", false},
    {"bound prototype actual in assertion", "type Outer = module exports (Inner) type Inner = module end Inner end Outer type "
        "Factory(k: Integer) = module imports (Outer) exports (Produce) function Produce returns "
        "r: Outer = imports (k) begin end Produce end Factory type M = module imports (Factory) "
        "const seed := 21 type Fixed = Factory(seed) type Selected = Fixed.Produce.Inner function "
        "Make returns r: Selected = pre (seed = 21) begin end Make end M ", true},
    {"bound prototype actual assertion only", "type Outer = module exports (Inner) type Inner = module end Inner end Outer type "
        "Factory(k: Integer) = module imports (Outer) exports (Produce) function Produce returns "
        "r: Outer = imports (k) begin end Produce end Factory type M = module imports (Factory) "
        "const seed := 21 type Fixed = Factory(seed) type Selected = Fixed.Produce.Inner function "
        "Make returns r: Selected = begin const copy := seed end Make end M ", false},
    {"ordinary implicit imports still conflict", "type TestA = module exports (TestT) const k := 1 "
        "type TestT = module imports (k) end TestT end TestA "
        "type TestB = module exports (TestT) const k := 2 type TestT = module imports (k) end TestT end TestB "
        "type M = module imports (TestA, TestB) procedure use(x: TestA.TestT, y: TestB.TestT) = begin end use end M", false},
    {"pending reexport result ItsType", "type Root = module exports (TestT with (:=)) type TestT = module exports (:=) const hidden := 42 "
        "end TestT end Root type First = module imports (Root) exports (TestT with (:=)) type TestT = Root.TestT "
        "end First type Second = module imports (First) exports (TestT with (:=)) type TestT = First.TestT end "
        "Second type M = module imports (Second) function Make returns r: Second.TestT = begin end "
        "Make initially imports (Make) begin const saved := Make var copy: saved.ItsType end start end M ", true},
    {"pending reexport ItsType needs value", "type Root = module exports (TestT with (:=)) type TestT = module exports (:=) const hidden := 42 "
        "end TestT end Root type First = module imports (Root) exports (TestT with (:=)) type TestT = Root.TestT "
        "end First type Second = module imports (First) exports (TestT with (:=)) type TestT = First.TestT end "
        "Second type M = module imports (Second) type Invalid = Second.TestT.ItsType end M ", false},
    {"pending reexport ItsType keeps opacity", "type Root = module exports (TestT with (:=)) type TestT = module exports (:=) const hidden := 42 "
        "end TestT end Root type First = module imports (Root) exports (TestT with (:=)) type TestT = Root.TestT "
        "end First type Second = module imports (First) exports (TestT with (:=)) type TestT = First.TestT end "
        "Second type M = module imports (Second) function Make returns r: Second.TestT = begin end "
        "Make initially imports (Make) begin const saved := Make var copy: saved.ItsType const forbidden := copy.hidden "
        "end start end M ", false},
    {"enum import values", "type TestE = (red, blue) type M = module imports (TestE) "
        "const c := red end M", true},
    {"enum module isolation", "type TestE = (red, blue) type M = module "
        "const c := red end M", false},
    {"module self", "type M = module self const x := self end M", true},
    {"module exports", "type M = module exports (p) procedure p = begin end p end M", true},
    {"missing export", "type M = module exports (missing) end M", false},
    {"import is not component", "type TestT = SignedInt type M = module "
        "imports (TestT) exports (TestT) end M", false},
    {"import local conflict", "type TestT = SignedInt type M = module "
        "imports (TestT) type TestT = SignedInt end M", false},
    {"transitive assertion", "type M = module const n := 1 "
        "procedure p = imports (n) begin end p "
        "procedure q = imports (p) pre (n > 0) begin p end q end M", true},
    {"transitive executable", "type M = module const n := 1 "
        "procedure p = imports (n) begin end p "
        "procedure q = imports (p) begin var x: SignedInt := n end q end M", false},
    {"transitive cycle", "type M = module const n := 1 "
        "procedure p = imports (n, forward q) forward "
        "procedure q = imports (p) pre (n > 0) begin p end q "
        "procedure p = begin q end p end M", true},
    {"prototype module formal", "type M(n: Integer) = module "
        "const x := n invariant (n in Integer) end M", true},
    {"selection deferred", "type M = module var x: SignedInt "
        "const y := x.component end M", true},
    {"include deferred", "include External from 'external.euc' type TestT = SignedInt", true},
    {"record field", "type M = module type TestR = record var f: SignedInt end TestR "
        "var r: TestR const n := r.f end M", true},
    {"record constant through type", "type M = module "
        "type TestR = record const n := 1 end TestR const x := TestR.n end M", true},
    {"variable through type", "type M = module type TestR = record var f: SignedInt end TestR "
        "const n := TestR.f end M", false},
    {"unknown record field", "type M = module type TestR = record var f: SignedInt end TestR "
        "var r: TestR const n := r.missing end M", false},
    {"record alias field", "type M = module type TestR = record var f: SignedInt end TestR "
        "type TestA = TestR type TestB = TestA var r: TestB const n := r.f end M", true},
    {"cyclic alias selection", "type M = module type TestA = forward type TestB = TestA type TestA = TestB "
        "var r: TestA const n := r.f end M", false},
    {"exported module routine", "type ExampleIO = module exports (write) "
        "procedure write(x: Integer) = begin end write end ExampleIO "
        "type M = module imports (ExampleIO) procedure p = imports (ExampleIO) "
        "begin ExampleIO.write(1) end p end M", true},
    {"private module routine", "type ExampleIO = module "
        "procedure write(x: Integer) = begin end write end ExampleIO "
        "type M = module imports (ExampleIO) procedure p = imports (ExampleIO) "
        "begin ExampleIO.write(1) end p end M", false},
    {"exported module variable", "type TestA = module exports (var x) var x: SignedInt end TestA "
        "type M = module imports (TestA) var a: TestA const n := a.x end M", true},
    {"module variable through type", "type TestA = module exports (var x) var x: SignedInt end TestA "
        "type M = module imports (TestA) const n := TestA.x end M", false},
    {"internal module field", "type TestA = module self var x: SignedInt "
        "const n := self.x end TestA", true},
    {"opaque record field", "type TestA = module exports (TestR with (f)) "
        "type TestR = record var f: SignedInt end TestR end TestA "
        "type M = module imports (TestA) var r: TestA.TestR const n := r.f end M", true},
    {"opaque hidden field", "type TestA = module exports (TestR) "
        "type TestR = record var f: SignedInt end TestR end TestA "
        "type M = module imports (TestA) var r: TestA.TestR const n := r.f end M", false},
    {"opaque other field", "type TestA = module exports (TestR with (f)) "
        "type TestR = record var f, hidden: SignedInt end TestR end TestA "
        "type M = module imports (TestA) var r: TestA.TestR const n := r.hidden end M", false},
    {"opaque alias", "type TestA = module exports (TestR) "
        "type TestR = record var f: SignedInt end TestR end TestA type Alias = TestA.TestR "
        "type M = module imports (Alias) var r: Alias const n := r.f end M", false},
    {"opaque alias visible", "type TestA = module exports (TestR with (f)) "
        "type TestR = record var f: SignedInt end TestR end TestA type Alias = TestA.TestR "
        "type M = module imports (Alias) var r: Alias const n := r.f end M", true},
    {"bad export with field", "type TestA = module exports (TestR with (missing)) "
        "type TestR = record var f: SignedInt end TestR end TestA", false},
    {"with requires type", "type TestA = module exports (x with (missing)) "
        "var x: SignedInt end TestA", false},
    {"nested with", "type TestA = module exports (TestN with (TestR with (f))) "
        "type TestN = module exports (TestR with (f)) type TestR = record var f: SignedInt end TestR "
        "end TestN end TestA type M = module imports (TestA) var r: TestA.TestN.TestR const n := r.f end M", true},
    {"nested with intersection", "type TestA = module exports (TestN with (TestR)) "
        "type TestN = module exports (TestR with (f)) type TestR = record var f: SignedInt end TestR "
        "end TestN end TestA type M = module imports (TestA) var r: TestA.TestN.TestR const n := r.f end M", false},
    {"nested with cannot widen", "type TestA = module exports (TestN with (TestR with (f))) "
        "type TestN = module exports (TestR) type TestR = record var f: SignedInt end TestR "
        "end TestN end TestA type M = module imports (TestA) var r: TestA.TestN.TestR const n := r.f end M", false},
    {"exported object type visibility", "type TestA = module exports (TestR, var object) "
        "type TestR = record var f: SignedInt end TestR var object: TestR end TestA "
        "type M = module imports (TestA) var a: TestA const n := a.object.f end M", false},
    {"array element field", "type M = module type TestR = record var f: SignedInt end TestR "
        "var a: array 1 .. 2 of TestR const n := a(1).f end M", true},
    {"pointer object field", "type M = module type TestR = record var f: SignedInt end TestR "
        "var objects: collection of TestR var p: ^objects const n := p^.f end M", true},
    {"function result field", "type M = module type TestR = record var f: SignedInt end TestR "
        "function make(x: Integer) returns r: TestR = begin end make "
        "const n := make(1).f end M", true},
    {"prototype record field", "type M = module type TestR(n: Integer) = "
        "record var f: SignedInt end TestR var r: TestR(2) const n := r.f end M", true},
    {"enum component", "type M = module type TestE = (red, blue) const n := TestE.red end M", true},
    {"opaque enum component", "type TestA = module exports (TestE with (red)) "
        "type TestE = (red, blue) end TestA type M = module imports (TestA) "
        "const n := TestA.TestE.red end M", true},
    {"opaque enum hidden", "type TestA = module exports (TestE with (red)) "
        "type TestE = (red, blue) end TestA type M = module imports (TestA) "
        "const n := TestA.TestE.blue end M", false},
    {"private re-export", "type TestA = module exports (TestN with (hidden)) "
        "type TestN = module const hidden := 1 end TestN end TestA", false},
    {"nested re-export cannot widen", "type TestA = module exports (TestN with (TestR with (hidden))) "
        "type TestN = module exports (TestR with (f)) "
        "type TestR = record var f, hidden: SignedInt end TestR end TestN end TestA", false},
    {"alias re-export cannot widen", "type TestA = module exports (TestR with (f)) "
        "type TestR = record var f, hidden: SignedInt end TestR end TestA "
        "type TestB = module imports (TestA) exports (TestT with (hidden)) type TestT = TestA.TestR end TestB", false},
    {"exported prototype object type visibility", "type TestA = module exports (TestR, var object) "
        "type TestR(n: Integer) = record var f: SignedInt end TestR var object: TestR(1) end TestA "
        "type M = module imports (TestA) var a: TestA const n := a.object.f end M", false},
    {"function array result", "type M = module type TestR = record var f: SignedInt end TestR "
        "function make(x: Integer) returns a: array 1 .. 2 of TestR = begin end make "
        "const n := make(1)(1).f end M", true},
    {"opaque standard component", "type TestA = module exports (TestI) "
        "type TestI = SignedInt end TestA type M = module imports (TestA) "
        "const n := TestA.TestI.size end M", false},
    {"exported standard component deferred", "type TestA = module exports (TestI with (size)) "
        "type TestI = SignedInt end TestA type M = module imports (TestA) "
        "const n := TestA.TestI.size end M", true},
    {"qualified source order", "type TestA = module self const n := self.later "
        "const later := 1 end TestA", false},
    {"enum export range resolved", "type TestA = module exports (TestE with (red .. blue)) "
        "type TestE = (red, blue) end TestA type M = module imports (TestA) "
        "const n := TestA.TestE.red end M", true},
    {"constant assignment", "type M = module procedure p = begin "
        "const x := 1 x := 2 end p end M", false},
    {"constant parameter assignment", "type M = module procedure p(x: Integer) = "
        "begin x := 2 end p end M", false},
    {"readonly parameter assignment", "type M = module procedure p(readonly x: SignedInt) = "
        "begin x := 2 end p end M", false},
    {"var parameter assignment", "type M = module procedure p(var x: SignedInt) = "
        "begin x := 2 end p end M", true},
    {"result assignment", "type M = module function f returns r: SignedInt = "
        "begin r := 2 end f end M", true},
    {"readonly import assignment", "type M = module var x: SignedInt "
        "procedure p = imports (x) begin x := 2 end p end M", false},
    {"var import assignment", "type M = module var x: SignedInt "
        "procedure p = imports (var x) begin x := 2 end p end M", true},
    {"variable imported const", "type M = module var x: SignedInt "
        "procedure p = imports (const x) begin end p end M", false},
    {"constant imported readonly", "type M = module const x := 1 "
        "procedure p = imports (readonly x) begin end p end M", false},
    {"type imported var", "type M = module procedure p = imports (var Integer) "
        "begin end p end M", false},
    {"readonly import upgrade", "type M = module var x: SignedInt "
        "procedure p = imports (x) begin procedure q = imports (var x) "
        "begin end q end p end M", false},
    {"duplicate variable import", "type M = module var x: SignedInt "
        "procedure p = imports (x) imports (var x) begin end p end M", false},
    {"default binding readonly", "type M = module procedure p = begin "
        "var x: SignedInt bind b to x b := 2 end p end M", false},
    {"var binding writable", "type M = module procedure p = begin "
        "var x: SignedInt bind var b to x b := 2 end p end M", true},
    {"readonly alias upgrade", "type M = module procedure p = begin "
        "var x: SignedInt bind b to x bind var c to b end p end M", false},
    {"binding constant", "type M = module const x := 1 bind b to x end M", false},
    {"loop parameter constant", "type M = module procedure p = begin "
        "for i in 1 .. 3 loop i := 2 end loop end p end M", false},
    {"discriminant constant", "type M = module procedure p(x: Integer) = begin "
        "case c := x of 1 => c := 2 end 1 end case end p end M", false},
    {"bound discriminant var", "type M = module procedure p(var x: SignedInt) = begin "
        "case var c bound to x of 1 => c := 2 end 1 end case end p end M", true},
    {"bound discriminant default readonly", "type M = module procedure p(var x: SignedInt) = begin "
        "case c bound to x of 1 => c := 2 end 1 end case end p end M", false},
    {"function var parameter forbidden", "type M = module function f(var x: SignedInt) = "
        "begin end f end M", false},
    {"function readonly parameter forbidden", "type M = module function f(readonly x: SignedInt) = "
        "begin end f end M", false},
    {"function var import forbidden", "type M = module var x: SignedInt "
        "function f = imports (var x) begin end f end M", false},
    {"function readonly import", "type M = module var x: SignedInt "
        "function f returns r: SignedInt = imports (x) begin return (x) end f end M", true},
    {"known call arity", "type M = module procedure p(x: Integer) = begin end p "
        "procedure q = imports (p) begin p end q end M", false},
    {"extra call argument", "type M = module procedure p(x: Integer) = begin end p "
        "procedure q = imports (p) begin p(1, 2) end q end M", false},
    {"var argument literal", "type M = module procedure p(var x: SignedInt) = begin end p "
        "procedure q = imports (p) begin p(1) end q end M", false},
    {"readonly argument literal", "type M = module procedure p(readonly x: SignedInt) = begin end p "
        "procedure q = imports (p) begin p(1) end q end M", false},
    {"readonly argument readonly variable", "type M = module "
        "procedure p(readonly x: SignedInt) = begin end p "
        "procedure q(readonly y: SignedInt) = imports (p) begin p(y) end q end M", true},
    {"var argument readonly variable", "type M = module "
        "procedure p(var x: SignedInt) = begin end p "
        "procedure q(readonly y: SignedInt) = imports (p) begin p(y) end q end M", false},
    {"var argument writable", "type M = module procedure p(var x: SignedInt) = begin end p "
        "procedure q(var y: SignedInt) = imports (p) begin p(y) end q end M", true},
    {"readonly array element", "type M = module procedure p(readonly a: array 1 .. 2 of SignedInt) = "
        "begin a(1) := 2 end p end M", false},
    {"readonly record field", "type M = module type TestR = record var f: SignedInt end TestR "
        "procedure p(readonly r: TestR) = begin r.f := 2 end p end M", false},
    {"packed component binding", "type M = module type TestR = packed record var f: SignedInt end TestR "
        "var r: TestR bind b to r.f end M", false},
    {"packed whole binding", "type M = module type TestR = packed record var f: SignedInt end TestR "
        "var r: TestR bind var b to r end M", true},
    {"machine component binding", "type M = module type TestR = machine dependent record "
        "var f(at 0): SignedInt end TestR var r: TestR bind b to r.f end M", false},
    {"default variable export readonly", "type TestA = module exports (x) var x: SignedInt end TestA "
        "type M = module imports (TestA) procedure p(var a: TestA) = "
        "imports (TestA) begin a.x := 2 end p end M", false},
    {"var export writable", "type TestA = module exports (var x) var x: SignedInt end TestA "
        "type M = module imports (TestA) procedure p(var a: TestA) = "
        "imports (TestA) begin a.x := 2 end p end M", true},
    {"constant export var", "type TestA = module exports (var x) const x := 1 end TestA", false},
    {"variable export const", "type TestA = module exports (const x) var x: SignedInt end TestA", false},
    {"readonly binding export var", "type TestA = module exports (var b) "
        "var x: SignedInt bind b to x end TestA", false},
    {"with default field readonly", "type TestA = module exports (TestR with (f)) "
        "type TestR = record var f: SignedInt end TestR end TestA "
        "type M = module imports (TestA) procedure p(var r: TestA.TestR) = "
        "begin r.f := 2 end p end M", false},
    {"with var field writable", "type TestA = module exports (TestR with (var f)) "
        "type TestR = record var f: SignedInt end TestR end TestA "
        "type M = module imports (TestA) procedure p(var r: TestA.TestR) = "
        "begin r.f := 2 end p end M", true},
    {"with re-export var upgrade", "type TestA = module exports (TestR with (f)) "
        "type TestR = record var f: SignedInt end TestR end TestA "
        "type TestB = module imports (TestA) exports (TestT with (var f)) type TestT = TestA.TestR end TestB", false},
    {"call imported var inaccessible", "type M = module var x: SignedInt "
        "procedure p = imports (var x) begin x := 1 end p "
        "procedure q = imports (p) begin p end q end M", false},
    {"call imported var readonly", "type M = module var x: SignedInt "
        "procedure p = imports (var x) begin x := 1 end p "
        "procedure q = imports (p, x) begin p end q end M", false},
    {"call imported var writable", "type M = module var x: SignedInt "
        "procedure p = imports (var x) begin x := 1 end p "
        "procedure q = imports (p, var x) begin p end q end M", true},
    {"readonly pointer writable collection", "type M = module "
        "var objects: collection of SignedInt var p: ^objects "
        "procedure update = imports (p, var objects) begin p^ := 1 end update end M", true},
    {"pointer readonly collection", "type M = module "
        "var objects: collection of SignedInt var p: ^objects "
        "procedure update = imports (var p, objects) begin p^ := 1 end update end M", false},
    {"pointer inaccessible collection", "type M = module "
        "var objects: collection of SignedInt var p: ^objects "
        "procedure update = imports (p) begin p^ := 1 end update end M", false},
    {"readonly module receiver", "type TestA = module exports (update) var x: SignedInt "
        "procedure update = imports (var x) begin x := 1 end update end TestA "
        "type M = module imports (TestA) procedure p(readonly a: TestA) = "
        "begin a.update end p end M", false},
    {"writable module receiver", "type TestA = module exports (update) var x: SignedInt "
        "procedure update = imports (var x) begin x := 1 end update end TestA "
        "type M = module imports (TestA) procedure p(var a: TestA) = "
        "begin a.update end p end M", true},
    {"forward var parameter", "type M = module procedure p(var x: SignedInt) = forward "
        "procedure p = begin x := 1 end p "
        "procedure q(readonly y: SignedInt) = imports (p) begin p(y) end q end M", false},
    {"packed array readonly argument", "type M = module "
        "procedure p(readonly x: SignedInt) = begin end p "
        "procedure q(var a: packed array 1 .. 2 of SignedInt) = imports (p) "
        "begin p(a(1)) end q end M", false},
    {"readonly function result field", "type M = module type TestR = record var f: SignedInt end TestR "
        "function make returns r: TestR = begin end make "
        "procedure p = imports (make) begin make.f := 1 end p end M", false},
    {"machine module field binding", "type TestA = machine dependent module exports (var x) "
        "var x: SignedInt end TestA type M = module imports (TestA) "
        "procedure p(var a: TestA) = begin bind var b to a.x b := 1 end p end M", true},
    {"incomplete variable type", "type M = module type TestT = forward "
        "var x: TestT type TestT = SignedInt end M", false},
    {"incomplete alias", "type TestT = forward type TestA = TestT type TestT = SignedInt", false},
    {"incomplete collection object", "type TestT = forward "
        "type TestC = collection of TestT type TestT = SignedInt", true},
    {"incomplete nested array object", "type TestT = forward "
        "type TestC = collection of array 1 .. 2 of TestT type TestT = SignedInt", false},
    {"own record type incomplete", "type TestR = record var self: TestR end TestR", false},
    {"own collection type", "type TestC = collection of TestC", true},
    {"recursive record collection", "type M = module type Node = forward "
        "var objects: collection of Node type Node = record "
        "var next: ^objects end Node end M", true},
    {"forward prototype collection", "type M = module type Node(tag: Boolean) = forward "
        "var objects: collection of Node(unknown) type Node = record "
        "case tag of true => var x: SignedInt end true "
        "otherwise => var y: SignedInt end case end Node end M", true},
    {"incomplete import type", "type TestT = forward "
        "type M = module imports (TestT) end M type TestT = SignedInt", false},
    {"complete former forward import", "type TestT = forward type TestT = SignedInt "
        "type M = module imports (TestT) var x: TestT end M", true},
    {"own type import", "type M = module imports (M) end M", false},
    {"module pending routine import", "type M = module procedure p = forward "
        "type TestN = module imports (p) end TestN procedure p = begin end p end M", false},
    {"module completed routine import", "type M = module procedure p = forward "
        "procedure p = begin end p type TestN = module imports (p) end TestN end M", true},
    {"forward import in ordinary routine", "type M = module "
        "procedure p = imports (forward q) begin q end p "
        "procedure q = begin end q end M", false},
    {"forward import nonroutine", "type M = module const x := 1 "
        "procedure p = imports (forward x) forward procedure p = begin end p end M", false},
    {"forward import in module", "type M = module procedure p = begin end p "
        "type TestN = module imports (forward p) end TestN end M", false},
    {"completion before future import", "type M = module "
        "procedure p = imports (forward q) forward procedure p = begin q end p "
        "procedure q = begin end q end M", false},
    {"completion before implicit import", "type M = module "
        "procedure p = imports (forward q) forward procedure p = begin end p "
        "const n := 1 procedure q = imports (n) begin end q end M", false},
    {"completion after dependencies", "type M = module "
        "procedure p = imports (forward q) forward const n := 1 "
        "procedure q = imports (n) begin end q procedure p = begin q end p end M", true},
    {"pervasive variable forbidden", "type M = module pervasive var x: SignedInt end M", false},
    {"pervasive bind forbidden", "type M = module var x: SignedInt "
        "pervasive bind y to x end M", false},
    {"pervasive variable parameter", "type M = module "
        "procedure p(pervasive var x: SignedInt) = begin end p end M", false},
    {"pervasive constant parameter", "type M = module "
        "procedure p(pervasive x: Integer) = begin "
        "procedure q = begin const n := x end q end p end M", true},
    {"pervasive explicit routine imports", "type M = module const x := 1 "
        "pervasive procedure p = imports (x) begin end p end M", false},
    {"pervasive empty import list", "type M = module pervasive procedure p = "
        "imports () thus (Ignored) begin end p end M", true},
    {"pervasive module imports", "type M = module type TestI = SignedInt "
        "pervasive type TestN = module imports (TestI) end TestN end M", false},
    {"pervasive forward module imports", "type M = module type TestI = SignedInt "
        "pervasive type TestN = forward type TestN = module imports (TestI) end TestN end M", false},
    {"pervasive variable import", "type M = module var x: SignedInt "
        "procedure p = imports (pervasive x) begin end p end M", false},
    {"pervasive imported routine dependencies", "type M = module const x := 1 "
        "procedure p = imports (x) begin end p "
        "procedure q = imports (pervasive p) begin p end q end M", false},
    {"inline forward forbidden", "type M = module inline procedure p = forward "
        "procedure p = begin end p end M", false},
    {"inline recursion forbidden", "type M = module inline procedure p = "
        "imports (p) begin p end p end M", false},
    {"inline nonrecursive", "type M = module inline procedure p(x: Integer) = "
        "begin end p procedure q = imports (p) begin p(1) end q end M", true},
    {"qualified incomplete type", "type M = module self type TestT = forward "
        "var x: self.TestT type TestT = SignedInt end M", false},
    {"qualified incomplete collection", "type M = module self type TestT = forward "
        "var objects: collection of self.TestT type TestT = SignedInt end M", true},
    {"pervasive copied discriminant import", "type M = module procedure p = begin "
        "case c := 1 of 1 => procedure q = imports (pervasive c) "
        "begin const n := c end q end 1 end case end p end M", true},
    {"enum alias imports values", "type TestE = (red, blue) type TestA = TestE type TestB = TestA "
        "type M = module imports (TestB) const n := red end M", true},
    {"local enum alias import", "type M = module type TestE = (red, blue) type TestA = TestE "
        "procedure p = imports (TestA) begin const n := blue end p end M", true},
    {"completed forward enum alias", "type TestE = forward type TestE = (red, blue) "
        "type TestA = TestE type M = module imports (TestA) const n := red end M", true},
    {"enum alias readonly import invalid", "type TestE = (red, blue) type TestA = TestE "
        "type M = module imports (readonly TestA) const n := red end M", false},
    {"opaque alias keeps enum values hidden", "type TestA = module exports (TestE) "
        "type TestE = (red, blue) end TestA type Alias = TestA.TestE "
        "type M = module imports (Alias) const n := red end M", false},
    {"module alias assertion dependencies", "type M = module const n := 1 "
        "type Origin = module imports (n) end Origin type Alias = Origin "
        "procedure p = imports (Alias) pre (n > 0) begin end p end M", true},
    {"module alias dependencies assertion only", "type M = module const n := 1 "
        "type Origin = module imports (n) end Origin type Alias = Origin "
        "procedure p = imports (Alias) begin const x := n end p end M", false},
    {"parameterized enum alias", "type TestE(n: Integer) = (red, blue) type Alias = TestE(1) "
        "type M = module imports (Alias) const n := red end M", true},
    {"parameterized module dependencies", "type M = module const limit := 1 "
        "type Gen(k: Integer) = module imports (limit) invariant (k > 0) end Gen "
        "type Alias = Gen(1) procedure p = imports (Alias) "
        "pre (limit > 0) begin end p end M", true},
    {"parameterized dependencies assertion only", "type M = module const limit := 1 "
        "type Gen(k: Integer) = module imports (limit) end Gen "
        "type Alias = Gen(1) procedure p = imports (Alias) "
        "begin const n := limit end p end M", false},
    {"qualified module alias dependencies", "type Root = module exports (Inner) const limit := 1 "
        "type Inner = module imports (limit) end Inner end Root "
        "type Alias = Root.Inner type M = module imports (Alias) "
        "procedure p = imports (Alias) pre (limit > 0) begin end p end M", true},
    {"qualified private module dependency", "type Root = module const limit := 1 "
        "type Inner = module imports (limit) end Inner end Root "
        "type Alias = Root.Inner type M = module imports (Alias) end M", false},
    {"qualified signature dependencies", "type Root = module exports (TestT) "
        "type Index = 1 .. 10 type TestT(n: Index) = array 1 .. n of SignedInt end Root "
        "type M = module imports (Root) procedure p(x: Root.TestT(1)) = "
        "pre (1 in Index) begin end p end M", true},
    {"qualified component name not made free", "type Root = module exports (TestT) "
        "type Index = 1 .. 10 type TestT(n: Index) = array 1 .. n of SignedInt end Root "
        "type M = module imports (Root) procedure p(x: Root.TestT(1)) = "
        "pre (1 in TestT(1)) begin end p end M", false},
    {"qualified signature dependency assertion only", "type Root = module exports (TestT) "
        "type Index = 1 .. 10 type TestT(n: Index) = array 1 .. n of SignedInt end Root "
        "type M = module imports (Root) procedure p(x: Root.TestT(1)) = "
        "begin var y: Index end p end M", false},
    {"actual parameter dependency", "type M = module const limit := 2 "
        "type TestV(n: Integer) = array 1 .. n of SignedInt type Alias = TestV(limit) "
        "procedure p = imports (Alias) pre (limit > 0) begin end p end M", true},
    {"actual parameter dependency assertion only", "type M = module const limit := 2 "
        "type TestV(n: Integer) = array 1 .. n of SignedInt type Alias = TestV(limit) "
        "procedure p = imports (Alias) begin const n := limit end p end M", false},
    {"qualified actual dependency keeps path", "type Root = module exports (n) const n := 2 end Root "
        "type M = module imports (Root) type TestV(k: Integer) = array 1 .. k of SignedInt "
        "type Alias = TestV(Root.n) procedure p = imports (Alias) "
        "pre (Root.n > 0) begin end p end M", true},
    {"qualified actual component not made free", "type Root = module exports (n) const n := 2 end Root "
        "type M = module imports (Root) type TestV(k: Integer) = array 1 .. k of SignedInt "
        "type Alias = TestV(Root.n) procedure p = imports (Alias) "
        "pre (n > 0) begin end p end M", false},
    {"free variable subrange", "type M = module var n: SignedInt "
        "type Index = 1 .. n end M", false},
    {"free variable inline array", "type M = module var n: SignedInt "
        "var data: array 1 .. n of SignedInt end M", false},
    {"free readonly formal bound", "type M = module procedure p(readonly n: SignedInt) = "
        "begin type Index = 1 .. n end p end M", false},
    {"constant formal bound", "type M = module procedure p(n: Integer) = "
        "begin type Index = 1 .. n end p end M", true},
    {"copied bound constant", "type M = module var x: SignedInt const n := x "
        "type Index = 1 .. n end M", true},
    {"free result identifier", "type M = module function f returns r: SignedInt = "
        "begin type Index = 1 .. r end f end M", false},
    {"free collection count", "type M = module var n: SignedInt "
        "type Objects = counted n collection of SignedInt end M", false},
    {"pointer collection exception", "type M = module var objects: collection of SignedInt "
        "type Pointer = ^objects end M", true},
    {"pointer target index exception", "type M = module "
        "var objects: array 1 .. 2 of collection of SignedInt var i: SignedInt "
        "type Pointer = ^objects(i) end M", true},
    {"collection zone exception", "type M = module var zone: SignedInt "
        "type Objects = collection of SignedInt in zone end M", true},
    {"prototype actual free variable", "type M = module "
        "type TestV(n: Integer) = array 1 .. n of SignedInt var size: SignedInt "
        "type Alias = TestV(size) end M", false},
    {"prototype actual constant", "type M = module "
        "type TestV(n: Integer) = array 1 .. n of SignedInt const size := 2 "
        "type Alias = TestV(size) end M", true},
    {"record local field is not a constant bound", "type TestR = record var n: SignedInt "
        "var data: array 1 .. n of SignedInt end TestR", false},
    {"record external bound free", "type M = module var n: SignedInt "
        "type TestR = record var data: array 1 .. n of SignedInt end TestR end M", false},
    {"nested closed routine ordinary reads", "type M = module var n: SignedInt "
        "procedure p = imports (n) begin const copy := n end p end M", true},
    {"nested module own type checked", "type M = module type TestN = module "
        "var n: SignedInt type TestA = array 1 .. n of SignedInt end TestN end M", false},
    {"type namespace uses declared type", "type TestN = module exports (TestT) type TestT = SignedInt end TestN "
        "type M = module imports (TestN) var n: TestN type Alias = n.TestT end M", true},
    {"type namespace actual expression still checked", "type M = module "
        "type TestN = module exports (TestT) type TestT = SignedInt end TestN "
        "var objects: array 1 .. 2 of TestN var i: SignedInt type Alias = objects(i).TestT end M", false},
    {"pure function in type", "type M = module function upperBound(x: Integer) returns r: SignedInt = "
        "begin return (x) end upperBound type TestA = array 1 .. upperBound(2) of SignedInt end M", true},
    {"variable importing function in type", "type M = module var limit: SignedInt "
        "function upperBound(x: Integer) returns r: SignedInt = imports (limit) "
        "begin return (limit) end upperBound type TestA = array 1 .. upperBound(2) of SignedInt end M", false},
    {"bare variable importing function", "type M = module var limit: SignedInt "
        "function upperBound returns r: SignedInt = imports (limit) "
        "begin return (limit) end upperBound type TestA = array 1 .. upperBound of SignedInt end M", false},
    {"transitive variable importing function", "type M = module var limit: SignedInt "
        "function upperBound(x: Integer) returns r: SignedInt = imports (limit) "
        "begin return (limit) end upperBound function wrapper(x: Integer) returns r: SignedInt = "
        "imports (upperBound) begin return (upperBound(x)) end wrapper "
        "type TestA = array 1 .. wrapper(2) of SignedInt end M", false},
    {"ordinary variable importing call", "type M = module var limit: SignedInt "
        "function upperBound(x: Integer) returns r: SignedInt = imports (limit) "
        "begin return (limit) end upperBound procedure p = imports (upperBound) "
        "begin const n := upperBound(2) end p end M", true},
    {"pure call with free variable actual", "type M = module var n: SignedInt "
        "function upperBound(x: Integer) returns r: SignedInt = begin return (x) end upperBound "
        "type TestA = array 1 .. upperBound(n) of SignedInt end M", false},
    {"namespace qualifier keeps call restriction", "type M = module var limit: SignedInt "
        "type TestN = module exports (TestT) type TestT = SignedInt end TestN "
        "function make returns r: TestN = imports (limit) begin end make "
        "type Alias = make.TestT end M", false},
    {"qualified variable importing function in type", "type Provider = module exports (upperBound) "
        "var limit: SignedInt function upperBound(x: Integer) returns r: SignedInt = "
        "imports (limit) begin return (limit) end upperBound end Provider "
        "type M = module imports (Provider) type TestA = 1 .. Provider.upperBound(1) end M", false},
    {"variable formal in dependent signature", "type M = module "
        "procedure p(var n: SignedInt, a: array 1 .. n of SignedInt) = begin end p end M", false},
    {"constant formal in dependent signature", "type M = module "
        "procedure p(n: Integer, a: array 1 .. n of SignedInt) = begin end p end M", true},
    {"routine converter argument is not call", "type M = machine dependent module var x: SignedInt "
        "function f returns r: SignedInt = imports (x) begin return (x) end f "
        "converter link(function) returns Integer type TestA = 1 .. link(f) end M", true},
    {"unresolved type component stays deferred", "type M = module var n: 1 .. 10 "
        "type Alias = n.ItsType end M", true},
    {"similar local case", "type Main = module var itemCount: SignedInt var itemcount: SignedInt end Main", false},
    {"similar local breaks", "type Main = module const item_count := 1 const ItemCount := 2 end Main", false},
    {"open block redeclaration", "type Main = module initially begin var amount: SignedInt "
        "begin var amount: SignedInt end end start end Main", false},
    {"closed local redeclaration", "type Main = module var amount: SignedInt procedure Use = "
        "begin var amount: SignedInt end Use end Main", true},
    {"closed pervasive collision", "type Main = module pervasive type NumberKind = SignedInt "
        "procedure Use = begin var numberKind: SignedInt end Use end Main", false},
    {"imported similar declaration", "type NumberKind = module end NumberKind type Main = module imports (NumberKind) "
        "var numberkind: SignedInt end Main", false},
    {"open formal collision", "type Main = module var amount: SignedInt "
        "procedure Use(amount: SignedInt) = begin end Use end Main", false},
    {"formal source order", "type Main = module procedure Use(amount: SignedInt) = begin end Use "
        "var amount: SignedInt end Main", true},
    {"pervasive Boolean cannot be shadowed", "type Main = module const true := 1 end Main", false},
    {"pervasive Char cannot be shadowed", "type Main = module type Char = Boolean end Main", false},
    {"pervasive Integer range cannot be shadowed", "type Main = module type SignedInt = 1 .. 3 end Main", false},
    {"pervasive maximum cannot be shadowed", "type Main = module const stringMaxLength := 3 end Main", false},
    {"pervasive alias dependencies", "type Main = module type ColorKind = (red, blue) "
        "pervasive type Alias = ColorKind procedure Use(value: Alias) = "
        "begin assert (value = ColorKind.red) end Use end Main", true},
    {"pervasive alias dependency only in assertions", "type Main = module type ColorKind = (red, blue) "
        "pervasive type Alias = ColorKind procedure Use(value: Alias) = "
        "begin const chosen := ColorKind.red end Use end Main", false},
    {"enum range middle", "type Palette = module exports (ColorKind with (red .. blue)) "
        "type ColorKind = (red, green, blue, black) end Palette "
        "type Main = module imports (Palette) const chosen := Palette.ColorKind.green end Main", true},
    {"enum range hides outside", "type Palette = module exports (ColorKind with (red .. blue)) "
        "type ColorKind = (red, green, blue, black) end Palette "
        "type Main = module imports (Palette) const chosen := Palette.ColorKind.black end Main", false},
    {"enum range reversed is empty", "type Palette = module exports (ColorKind with (blue .. red)) "
        "type ColorKind = (red, green, blue) end Palette "
        "type Main = module imports (Palette) const chosen := Palette.ColorKind.green end Main", false},
    {"enum range standalone", "type Palette = module exports (red .. blue) "
        "type ColorKind = (red, green, blue, black) end Palette "
        "type Main = module imports (Palette) const chosen := Palette.green end Main", true},
    {"enum range standalone private", "type Palette = module exports (red .. blue) "
        "type ColorKind = (red, green, blue, black) end Palette "
        "type Main = module imports (Palette) const chosen := Palette.black end Main", false},
    {"enum range wrong domain", "type Palette = module exports (ColorKind with (red .. north)) "
        "type ColorKind = (red, blue) type CompassKind = (north, south) end Palette", false},
    {"enum range numeric bounds", "type Palette = module exports (ColorKind with (0 .. 1)) "
        "type ColorKind = (red, blue) end Palette", false},
    {"enum range non-enum type", "type Palette = module exports (NumberKind with (0 .. 1)) "
        "type NumberKind = 0 .. 3 end Palette", false},
    {"enum range manifested standard call", "type Palette = module exports (ColorKind with (ColorKind.Val(0) .. ColorKind.Val(1))) "
        "type ColorKind = (red, blue, black) end Palette "
        "type Main = module imports (Palette) const chosen := Palette.ColorKind.blue end Main", true},
    {"enum range Boolean", "type Palette = module exports (TruthKind with (false .. true)) "
        "type TruthKind = Boolean end Palette type Main = module imports (Palette) "
        "const chosen := Palette.TruthKind.true end Main", true},
    {"enum alias imports its values", "type Main = module type ColorKind = (red, blue) type Alias = ColorKind "
        "procedure Use = imports (Alias) begin const chosen := blue end Use end Main", true},
    {"qualified enum alias imports visible values", "type Palette = module exports (ColorKind with (red .. blue)) "
        "type ColorKind = (red, green, blue, black) end Palette type Main = module imports (Palette) "
        "type Alias = Palette.ColorKind procedure Use = imports (Alias) begin const chosen := green end Use end Main", true},
    {"qualified enum alias does not import hidden values", "type Palette = module exports (ColorKind with (red .. blue)) "
        "type ColorKind = (red, green, blue, black) end Palette type Main = module imports (Palette) "
        "type Alias = Palette.ColorKind procedure Use = imports (Alias) begin const chosen := black end Use end Main", false},
    {"enum alias reexport preserves restrictions", "type Palette = module exports (ColorKind with (red .. green)) "
        "type ColorKind = (red, green, blue, black) end Palette type Wrapper = module imports (Palette) "
        "exports (Alias with (red .. black)) type Alias = Palette.ColorKind end Wrapper", false},
    {"readonly external qualified import",
        "type M = module var shared: SignedInt := 0 type TestWriter = module imports "
        "(var shared) exports (Write) procedure Write = imports (var shared) begin "
        "shared := 1 end Write end TestWriter var writer: TestWriter procedure Call = "
        "imports (writer, shared) begin writer.Write end Call end M", false},
    {"writable receiver readonly external import",
        "type M = module var shared: SignedInt := 0 type TestWriter = module imports "
        "(var shared) exports (Write) procedure Write = imports (var shared) begin "
        "shared := 1 end Write end TestWriter var writer: TestWriter procedure Call = "
        "imports (var writer, shared) begin writer.Write end Call end M", false},
    {"readonly receiver writable external import",
        "type M = module var shared: SignedInt := 0 type TestWriter = module imports "
        "(var shared) exports (Write) procedure Write = imports (var shared) begin "
        "shared := 1 end Write end TestWriter var writer: TestWriter procedure Call = "
        "imports (writer, var shared) begin writer.Write end Call end M", true},
    {"writable receiver and external import",
        "type M = module var shared: SignedInt := 0 type TestWriter = module imports "
        "(var shared) exports (Write) procedure Write = imports (var shared) begin "
        "shared := 1 end Write end TestWriter var writer: TestWriter procedure Call = "
        "imports (var writer, var shared) begin writer.Write end Call end M", true},
    {"readonly enclosing array receiver",
        "type M = module type TestOuter = module exports (TestChild with (Write), var "
        "children) var state: SignedInt := 0 type TestChild = module imports (var "
        "state) exports (Write) procedure Write = imports (var state) begin state := "
        "1 end Write end TestChild var children: array 1 .. 2 of TestChild end "
        "TestOuter var outer: TestOuter procedure Call = imports (outer) begin "
        "outer.children(1).Write end Call end M", false},
    {"writable enclosing array receiver",
        "type M = module type TestOuter = module exports (TestChild with (Write), var "
        "children) var state: SignedInt := 0 type TestChild = module imports (var "
        "state) exports (Write) procedure Write = imports (var state) begin state := "
        "1 end Write end TestChild var children: array 1 .. 2 of TestChild end "
        "TestOuter var outer: TestOuter procedure Call = imports (var outer) begin "
        "outer.children(1).Write end Call end M", true},
    {"collection imported overlap var var",
        "type M = module var cells: collection of SignedInt var link: ^cells := "
        "cells.nil procedure Inspect(var item: SignedInt) = imports (var cells) "
        "begin end Inspect procedure Run = imports (Inspect, var cells, var link) "
        "begin Inspect(link^) end Run end M", false},
    {"collection imported overlap var readonly",
        "type M = module var cells: collection of SignedInt var link: ^cells := "
        "cells.nil procedure Inspect(var item: SignedInt) = imports (cells) begin "
        "end Inspect procedure Run = imports (Inspect, var cells, var link) begin "
        "Inspect(link^) end Run end M", false},
    {"collection imported overlap readonly var",
        "type M = module var cells: collection of SignedInt var link: ^cells := "
        "cells.nil procedure Inspect(readonly item: SignedInt) = imports (var cells) "
        "begin end Inspect procedure Run = imports (Inspect, var cells, var link) "
        "begin Inspect(link^) end Run end M", false},
    {"collection imported overlap readonly readonly",
        "type M = module var cells: collection of SignedInt var link: ^cells := "
        "cells.nil procedure Inspect(readonly item: SignedInt) = imports (cells) "
        "begin end Inspect procedure Run = imports (Inspect, var cells, var link) "
        "begin Inspect(link^) end Run end M", false},
    {"collection imported overlap value var",
        "type M = module var cells: collection of SignedInt var link: ^cells := "
        "cells.nil procedure Inspect(item: SignedInt) = imports (var cells) begin "
        "end Inspect procedure Run = imports (Inspect, var cells, var link) begin "
        "Inspect(link^) end Run end M", true},
    {"collection imported overlap value readonly",
        "type M = module var cells: collection of SignedInt var link: ^cells := "
        "cells.nil procedure Inspect(item: SignedInt) = imports (cells) begin end "
        "Inspect procedure Run = imports (Inspect, var cells, var link) begin "
        "Inspect(link^) end Run end M", true},
    {"collection argument overlap var var",
        "type M = module var cells: checkable collection of SignedInt var link: "
        "^cells := cells.nil procedure Inspect(var pool: checkable collection of "
        "SignedInt, var item: SignedInt) = begin end Inspect procedure Run = imports "
        "(Inspect, var cells, var link) begin Inspect(cells, link^) end Run end M", false},
    {"collection argument overlap var readonly",
        "type M = module var cells: checkable collection of SignedInt var link: "
        "^cells := cells.nil procedure Inspect(var pool: checkable collection of "
        "SignedInt, readonly item: SignedInt) = begin end Inspect procedure Run = "
        "imports (Inspect, var cells, var link) begin Inspect(cells, link^) end Run "
        "end M", false},
    {"collection argument overlap var value",
        "type M = module var cells: checkable collection of SignedInt var link: "
        "^cells := cells.nil procedure Inspect(var pool: checkable collection of "
        "SignedInt, item: SignedInt) = begin end Inspect procedure Run = imports "
        "(Inspect, var cells, var link) begin Inspect(cells, link^) end Run end M", true},

    {"collection owner overlap var same",
        "type M = module type TestPool = module exports (var cells, var link) var "
        "cells: checkable collection of SignedInt var link: ^cells := cells.nil end "
        "TestPool var owner, other: TestPool procedure Inspect(var pool: TestPool, "
        "var item: SignedInt) = begin end Inspect procedure Run = imports (Inspect, "
        "var owner, var other) begin Inspect(owner, owner.link^) end Run end M", false},
    {"collection owner overlap readonly same",
        "type M = module type TestPool = module exports (var cells, var link) var "
        "cells: checkable collection of SignedInt var link: ^cells := cells.nil end "
        "TestPool var owner, other: TestPool procedure Inspect(readonly pool: "
        "TestPool, readonly item: SignedInt) = begin end Inspect procedure Run = "
        "imports (Inspect, var owner, var other) begin Inspect(owner, owner.link^) "
        "end Run end M", false},
    {"collection owner overlap var different",
        "type M = module type TestPool = module exports (var cells, var link) var "
        "cells: checkable collection of SignedInt var link: ^cells := cells.nil end "
        "TestPool var owner, other: TestPool procedure Inspect(var pool: TestPool, "
        "var item: SignedInt) = begin end Inspect procedure Run = imports (Inspect, "
        "var owner, var other) begin Inspect(owner, other.link^) end Run end M", true},
};

static bool run(const Test *test)
{
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    bool valid = lexer_scan(test->name, test->source, strlen(test->source), &tokens, NULL);
    if (ok && valid) valid = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok && valid) valid = semantic_resolve_names(&context);
    ok = ok && valid == test->valid && context.current->kind == SCOPE_GLOBAL;
    if (!ok) {
        fprintf(stderr, "FAIL: name resolution: %s (expected %s)\n",
                test->name, test->valid ? "valid" : "invalid");
        SemanticContext replay;
        bool ready = semantic_init(&replay, stderr);
        if (ready && lexer_scan(test->name, test->source, strlen(test->source), &tokens, stderr))
            ready = semantic_check_declarations(&replay, &tokens);
        if (ready) semantic_resolve_names(&replay);
        token_buffer_free(&tokens);
        semantic_destroy(&replay);
    }
    semantic_destroy(&context);
    return ok;
}

static bool links_test(void)
{
    const char *source = "type M = module const n := 1 "
        "procedure p = imports (n) begin var x: SignedInt := n end p end M";
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("links.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&context);
    if (ok) {
        AstNode *module = context.program->as.program.declarations->as.declaration.type;
        AstNode *constant = module->as.type_form.members;
        AstNode *procedure = constant->next;
        AstNode *routine = procedure->as.declaration.body;
        AstNode *local = routine->as.routine.body->as.single.value->as.scope.declarations;
        ok = routine->as.routine.imports->as.import.items->symbol == constant->symbol &&
            local->as.declaration.value->symbol == constant->symbol &&
            local->as.declaration.type->symbol &&
            strcmp(local->as.declaration.type->symbol->name, "SignedInt") == 0 &&
            local->as.declaration.type->symbol->scope == context.predefined &&
            !context.deferred_members && !context.deferred_includes;
    }
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: resolved symbol identities or lifetime\n", stderr);
    return ok;
}

/* An absent public argument must terminate without creating proxy ASTs on
 * each member/instantiation pass, even behind aliases and open pointers. */
static bool missing_array_argument_test(void)
{
    const char *receivers[] = {"p^", "old", "old.ItsType"};
    bool ok = true;
    for (size_t alias = 0; alias < 2; alias++) {
        for (size_t i = 0; i < sizeof(receivers) / sizeof(*receivers); i++) {
            char source[2048];
            snprintf(source, sizeof source,
                "type TestItem = module exports (var value) "
                "var value: SignedInt := 1 end TestItem\n"
                "type TestDirect(wrapper: TestItem, n: Integer) = array 1 .. n of SignedInt\n"
                "type TestLayer(owner: TestItem, width: Integer) = TestDirect(owner, width)\n"
                "type Main = module imports (TestDirect, TestLayer)\n"
                "procedure Inspect(var objects: checkable collection of %s(unknown, unknown), "
                "var p: ^objects) = begin\n"
                "const old := p^\nconst bad := %s.ops.value\nend Inspect end Main\n",
                alias ? "TestLayer" : "TestDirect", receivers[i]);
            FILE *stream = tmpfile();
            if (!stream) return false;
            SemanticContext context;
            TokenBuffer tokens = {0};
            const char *file = "project with spaces/missing-argument.euc";
            bool initialized = semantic_init(&context, stream);
            bool ready = initialized && lexer_scan(file, source, strlen(source), &tokens, stream);
            if (ready) ready = semantic_check_declarations(&context, &tokens);
            token_buffer_free(&tokens);
            bool resolved = ready && semantic_resolve_names(&context);
            const char *field = strstr(source, ".ops.value") + 1;
            size_t line = 1, column = 1;
            for (const char *c = source; c < field; c++) {
                if (*c == '\n') { line++; column = 1; }
                else column++;
            }
            char expected[256], output[2048];
            snprintf(expected, sizeof expected, "%s:%zu:%zu: error: unknown component 'ops'\n",
                file, line, column);
            rewind(stream);
            size_t length = fread(output, 1, sizeof output - 1, stream);
            output[length] = '\0';
            bool passed = ready && !resolved && context.diagnostics.errors == 1 &&
                strstr(output, expected) && strstr(output, ": note: type '");
            if (!passed) fprintf(stderr, "FAIL: missing array argument (%zu, %s)\n%s",
                alias, receivers[i], output);
            ok = passed && ok;
            if (initialized) semantic_destroy(&context);
            fclose(stream);
        }
    }
    return ok;
}

static bool diagnostic_test(void)
{
    static const struct { const char *source, *expected; } cases[] = {
        {"type Main = module\n type R = 1 .. 3\n var r: R\nend Main",
         "project with spaces/source.euc:3:6: error: declaration of 'r' conflicts with known similar identifier 'R' [Report 7.3.1]\n"
         "project with spaces/source.euc:2:7: note: known identifier 'R' is declared here\n"},
        {"type Main = module\n const item_count := 1\n const ItemCount := 2\nend Main",
         "project with spaces/source.euc:3:8: error: declaration of 'ItemCount' conflicts with known similar identifier 'item_count' [Report 7.3.1]\n"
         "project with spaces/source.euc:2:8: note: known identifier 'item_count' is declared here\n"},
        {"type Main = module\n const seed := 1\n procedure Use(seed: Integer) = begin end Use\nend Main",
         "project with spaces/source.euc:3:16: error: declaration of 'seed' conflicts with known similar identifier 'seed' [Report 7.3.1]\n"
         "project with spaces/source.euc:2:8: note: known identifier 'seed' is declared here\n"},
        {"type TestT = Missing",
         "project with spaces/source.euc:1:14: error: unknown identifier 'Missing'\n"},
        {"type M = module\nconst n := 1\nprocedure p = begin n := 2 end p\nend M",
         "project with spaces/source.euc:3:21: error: identifier 'n' is not visible here; an explicit import is required [Report 7.3.3]\n"
         "project with spaces/source.euc:2:7: note: declaration of 'n' is here\n"},
        {"type TestT = TestU\ntype TestU = Integer",
         "project with spaces/source.euc:1:14: error: identifier 'TestU' is used before its declaration [Report 6]\n"
         "project with spaces/source.euc:2:6: note: declaration of 'TestU' is here\n"},
        {"type M = module\n type TestR = record var f: SignedInt end TestR\n"
         " var r: TestR\n const n := r.missing\nend M",
         "project with spaces/source.euc:4:15: error: unknown component 'missing' [Report 7.2.2]\n"
         "project with spaces/source.euc:2:7: note: type 'TestR' is declared here\n"},
        {"type M = module\nprocedure p = begin\n const x := 1\n x := 2\nend p\nend M",
         "project with spaces/source.euc:4:2: error: assignment target is a constant [Report 9.1.1]\n"
         "project with spaces/source.euc:3:8: note: the declaration or value is here\n"},
        {"type M = module\nvar x: SignedInt\nprocedure p = imports (x) begin\n"
         " x := 2\nend p\nend M",
         "project with spaces/source.euc:4:2: error: assignment target is readonly [Report 9.1.1]\n"
         "project with spaces/source.euc:3:24: note: readonly access is established here\n"},
        {"type M = module\n type TestT = forward\n var x: TestT\n type TestT = SignedInt\nend M",
         "project with spaces/source.euc:3:9: error: incomplete type 'TestT' may only be used as the object type of a collection [Report 6]\n"
         "project with spaces/source.euc:2:7: note: declaration of 'TestT' is here\n"},
        {"type M = module\n pervasive var x: SignedInt\nend M",
         "project with spaces/source.euc:2:2: error: a variable must not be declared pervasive [Report 7.3]\n"},
        {"type M = module\nprocedure p = imports (forward q) forward\n"
         "procedure p = begin end p\nprocedure q = begin end q\nend M",
         "project with spaces/source.euc:3:11: error: definition of 'p' precedes the declaration of imported identifier 'q' [Report 10]\n"
         "project with spaces/source.euc:4:11: note: declaration of 'q' is here\n"},
        {"type M = module\n var n: SignedInt\n type TestA = 1 .. n\nend M",
         "project with spaces/source.euc:3:20: error: free variable 'n' must not occur in a type definition [Report 6]\n"
         "project with spaces/source.euc:2:6: note: variable 'n' is declared here\n"},
        {"type M = module\n var n: SignedInt\n function f(x: Integer) returns r: SignedInt =\n"
         " imports (n)\n begin return (n) end f\n type TestA = 1 .. f(1)\nend M",
         "project with spaces/source.euc:6:20: error: type definition must not call function 'f' because it imports variable 'n' [Report 6]\n"
         "project with spaces/source.euc:4:11: note: variable import dependency is established here\n"}
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        FILE *stream = tmpfile();
        if (!stream) return false;
        SemanticContext context;
        TokenBuffer tokens = {0};
        bool ready = semantic_init(&context, stream);
        ready = lexer_scan("project with spaces/source.euc", cases[i].source,
                            strlen(cases[i].source), &tokens, stream) && ready;
        if (ready) ready = semantic_check_declarations(&context, &tokens);
        bool rejected = ready && !semantic_resolve_names(&context);
        rewind(stream);
        char output[1024];
        size_t length = fread(output, 1, sizeof(output) - 1, stream);
        output[length] = 0;
        ok = rejected && strcmp(output, cases[i].expected) == 0 && ok;
        token_buffer_free(&tokens);
        semantic_destroy(&context);
        fclose(stream);
    }
    if (!ok) fputs("FAIL: name diagnostic locations or declaration notes\n", stderr);
    return ok;
}

static bool deferred_include_test(void)
{
    const char *source = "include External from 'external.euc' "
        "type M = module exports (TestT with (field)) "
        "type TestT = record var field: SignedInt end TestT var v: TestT const n := v.field "
        "const size := StorageUnit.size end M";
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("deferred.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    if (ok) ok = semantic_resolve_names(&context);
    ok = ok && context.deferred_members == 0 && context.deferred_includes == 1;
    token_buffer_free(&tokens);
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: resolved member and deferred include accounting\n", stderr);
    return ok;
}

static bool long_expression_test(void)
{
    size_t terms = 10000;
    char *source = malloc(terms * 2 + 100);
    if (!source) return false;
    size_t length = (size_t)sprintf(source, "type M = module const n := 1 const sum := n");
    for (size_t i = 1; i < terms; i++) {
        source[length++] = '+';
        source[length++] = 'n';
    }
    strcpy(source + length, " end M");
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("long.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    free(source);
    if (ok) ok = semantic_resolve_names(&context);
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: long expression name resolution\n", stderr);
    return ok;
}

static bool enum_ranges_test(void)
{
    const char *source = "type Palette = module exports (ColorKind with (blue .. red, red .. blue)) "
        "type ColorKind = (red, green, blue, black) end Palette "
        "type Main = module imports (Palette) type Alias = Palette.ColorKind "
        "procedure Use = imports (Alias) begin const chosen := green end Use end Main";
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("enum-ranges.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&context);
    ok = ok && !context.deferred_members;
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: enumeration export ranges remain unresolved\n", stderr);
    return ok;
}

static bool member_links_test(void)
{
    const char *source = "type TestA = module exports (TestR with (f)) "
        "type TestR = record var f: SignedInt end TestR end TestA "
        "type M = module imports (TestA) type Alias = TestA.TestR var r: Alias "
        "const n := r.f end M";
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("members.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&context);
    if (ok) {
        AstNode *a = context.program->as.program.declarations->as.declaration.type;
        AstNode *r = a->as.type_form.members;
        AstNode *field = r->as.declaration.type->as.type_form.members;
        AstNode *m = context.program->as.program.declarations->next->as.declaration.type;
        AstNode *alias = m->as.type_form.members;
        AstNode *selection = alias->next->next->as.declaration.value;
        ok = alias->as.declaration.type->symbol == r->symbol &&
            alias->as.declaration.type->member_policy &&
            alias->as.declaration.type->member_policy->exports ==
                a->as.type_form.exports->as.list.items->as.export.with &&
            selection->symbol == field->symbol && selection->member_checked &&
            selection->interface_scope == a->scope &&
            a->as.type_form.exports->as.list.items->as.export.with->
                as.list.items->as.export.target->symbol == field->symbol &&
            !context.deferred_members;
    }
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: member identity or opaque alias policy\n", stderr);
    return ok;
}

static bool record_component_links_test(void)
{
    const char *source = "type M = module type TestR = record const tag := 42 "
        "var value: SignedInt end TestR var data: array 1 .. 0 of TestR "
        "type ItemKind = data.ComponentType var item: ItemKind const n := item.tag end M";
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("components.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&context);
    if (ok) {
        AstNode *r = context.program->as.program.declarations->as.declaration.type->as.type_form.members;
        AstNode *array = r->next->as.declaration.type;
        AstNode *component = r->next->next->as.declaration.type;
        AstNode *use = r->next->next->next->next->as.declaration.value;
        ok = component->symbol->declaration->as.declaration.type == array->as.type_form.element &&
            use->symbol == r->as.declaration.type->as.type_form.members->as.declaration.names->symbol &&
            !context.deferred_members;
    }
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: record component must retain its bound definition and member links\n", stderr);
    return ok;
}

static bool long_alias_test(void)
{
    size_t aliases = 800;
    char *source = malloc(aliases * 80 + 200);
    if (!source) return false;
    size_t length = (size_t)sprintf(source,
        "type M = module type TestT0 = record var f: SignedInt end TestT0 ");
    for (size_t i = 1; i < aliases; i++)
        length += (size_t)sprintf(source + length, "type TestT%zu = TestT%zu ", i, i - 1);
    sprintf(source + length, "var r: TestT%zu const n := r.f end M", aliases - 1);
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("aliases.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    free(source);
    if (ok) ok = semantic_resolve_names(&context);
    ok = ok && !context.deferred_members;
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: iterative member lookup through long alias chain\n", stderr);
    return ok;
}

static bool collection_binding_test(void)
{
    const char *source = "type TestC = module exports (var objects) "
        "var objects: collection of SignedInt end TestC "
        "type M = module imports (TestC) var c: TestC var p: ^c.objects "
        "procedure update = imports (p, var c) begin p^ := 1 end update end M";
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("bindings.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&context);
    ok = ok && context.deferred_bindings == 0 && !context.deferred_members;
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: resolved selected collection binding accounting\n", stderr);
    return ok;
}

static bool dependency_links_test(void)
{
    const char *source = "type Root = module exports (TestT) type Index = 1 .. 10 "
        "type TestT(n: Index) = array 1 .. n of SignedInt end Root "
        "type M = module imports (Root) procedure p(x: Root.TestT(1)) = "
        "pre (1 in Index) begin end p end M";
    SemanticContext context;
    TokenBuffer tokens = {0};
    bool ok = semantic_init(&context, NULL);
    ok = lexer_scan("dependencies.euc", source, strlen(source), &tokens, NULL) && ok;
    if (ok) ok = semantic_check_declarations(&context, &tokens);
    token_buffer_free(&tokens);
    if (ok) ok = semantic_resolve_names(&context);
    if (ok) {
        AstNode *root_type = context.program->as.program.declarations->as.declaration.type;
        AstNode *index = root_type->as.type_form.members;
        AstNode *prototype = index->next;
        AstNode *module = context.program->as.program.declarations->next->as.declaration.type;
        Scope *scope = module->as.type_form.members->scope;
        bool found_index = false, found_component = false, leaked_component = false;
        for (ScopeImport *entry = scope->imports; entry; entry = entry->next) {
            if (entry->symbol == index->symbol && entry->implicit) found_index = true;
            if (entry->symbol == prototype->symbol) leaked_component = true;
        }
        for (NameDependency *entry = scope->dependencies; entry; entry = entry->next)
            if (entry->symbol == prototype->symbol && !entry->expose) found_component = true;
        ok = found_index && found_component && !leaked_component &&
            !context.deferred_members && !context.deferred_bindings;
    }
    semantic_destroy(&context);
    if (!ok) fputs("FAIL: qualified dependency identity or namespace isolation\n", stderr);
    return ok;
}

int main(void)
{
    size_t failures = !links_test() + !diagnostic_test() + !missing_array_argument_test() + !deferred_include_test() +
        !long_expression_test() + !member_links_test() + !long_alias_test() +
        !collection_binding_test() + !dependency_links_test() + !record_component_links_test() + !enum_ranges_test();
    size_t count = sizeof(tests) / sizeof(*tests);
    for (size_t i = 0; i < count; i++) failures += !run(&tests[i]);
    printf("%zu name resolution tests, %zu failures\n", count + 11, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
