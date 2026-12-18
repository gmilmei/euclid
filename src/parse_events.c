#include "parse_events.h"

const char *parse_construct_name(ParseConstruct kind)
{
    static const char *const names[] = {
        "program", "include", "declaration", "type", "module", "record",
        "variant", "variant arm", "routine", "parameters", "parameter",
        "binding", "block",
        "scope", "statement", "expression", "factor", "designator",
        "argument", "exports", "structured constant", "import", "export item",
        "precondition", "postcondition", "invariant", "initial action",
        "final action", "result", "address", "bits", "initialization", "code",
        "branch", "case object", "case arm", "labels", "label", "end label",
        "guard"
    };
    return names[kind];
}
