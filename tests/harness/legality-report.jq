# Independent consumer of the public partial report, not the C producer API.
def unique_ids:
  type == "array" and
  all(.[]; (.id | type == "string")) and
  ([.[].id] | length == (unique | length));
def ref($ids): . as $id | ($ids | index($id)) != null;
def optional_ref($ids): . == null or ref($ids);
def hex_bytes:
  type == "object" and .encoding == "hex" and
  (.data | type == "string" and test("^([0-9a-f]{2})*$"));
def ordinal:
  type == "number" and . >= 0 and . == floor;

. as $doc |
[.expressions[].id] as $expressions |
[.bindings[].id] as $bindings |
[.events[].id] as $events |
[.scopes[].id] as $scopes |
.format == "euclid-legality-report" and .version == 1 and .complete == false and
(.entry | type == "string") and
.coverage.checks == "observed_scalar_ranges" and
.coverage.guards == "local_if_and_short_circuit_only" and
(.coverage.excludes | index("full_reachability") != null) and
all(.expressions, .bindings, .events, .scopes, .checks, .obligations; unique_ids) and
(.sources | type == "array" and length > 0) and
all(.sources[]; (.path_bytes | hex_bytes) and (.content_bytes | hex_bytes)) and
all(.expressions[];
  (.type == "Integer" or .type == "Boolean") and
  (if .op == "binding" then .binding | ref($bindings) else true end) and
  all(.arguments[]?; ref($expressions))) and
all(.bindings[];
  (.event | ref($events)) and (.stored_from | optional_ref($expressions))) and
all(.scopes[]; (.parent | optional_ref($scopes)) and (.checking | type == "boolean")) and
all(.events[];
  . as $event |
  (.scope | ref($scopes)) and (.predecessor | optional_ref($events)) and
  (.guard | optional_ref($expressions)) and
  (.source.start.byte_offset | ordinal) and (.source.end.byte_offset | ordinal) and
  .source.start.byte_offset <= .source.end.byte_offset and
  .source.start.line >= 1 and .source.start.column >= 1 and
  any($doc.sources[];
    .path_bytes == $event.source.file_bytes and
    $event.source.end.byte_offset <= ((.content_bytes.data | length) / 2))) and
all(.checks[];
  (.event | ref($events)) and (.condition | ref($expressions)) and
  (.local_guard | optional_ref($expressions)) and
  (.source_exact | type == "boolean") and
  (.line_bytes == null or (.line_bytes | hex_bytes)) and
  all(.operands[]; ref($expressions)) and
  all(.unsigned_words[]; type == "boolean")) and
all(.obligations[]; (.event | ref($events)) and (.condition | ref($expressions)))
