#include "cgen_observer.h"
#include "cgen.h"
#include "program.h"
#include "worklist.h"
#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>

/* Deliberately retain no AST pointer from a synchronous callback. */
typedef struct RangeWitness {
    SourceSpan source;
    CgenScalarOperand value, lower, upper;
} RangeWitness;
typedef struct ObserverState {
    size_t scalars, unsigned_values, ranges, capacity;
    RangeWitness *witnesses;
    bool reject_scalar, reject_range;
    bool reject_control;
    size_t assignments, case_labels, controls, depth, control_capacity;
    struct ControlWitness *control_stack;
    struct BooleanWitness *booleans;
    size_t boolean_count, boolean_capacity;
} ObserverState;

typedef struct ControlWitness {
    CgenControlKind kind;
    size_t frame, condition;
    bool branch;
} ControlWitness;
typedef struct BooleanWitness { size_t frame, temporary; } BooleanWitness;

static bool scalar(void *user, const CgenScalarEvaluation *evaluation)
{
    ObserverState *state = user;
    assert(evaluation->site && evaluation->result.temporary);
    assert(evaluation->site->span.file_name && evaluation->site->span.start.line);
    assert(evaluation->type.kind == TYPE_INTEGER || evaluation->type.kind == TYPE_BOOLEAN ||
        evaluation->type.kind == TYPE_ENUM || evaluation->type.kind == TYPE_CHAR);
    state->scalars++;
    state->unsigned_values += evaluation->result.is_unsigned;
    if (evaluation->type.kind == TYPE_BOOLEAN) {
        BooleanWitness *grown = worklist_reserve(state->booleans, &state->boolean_capacity,
            state->boolean_count, 1, sizeof(*grown));
        if (!grown) return false;
        state->booleans = grown;
        grown[state->boolean_count++] = (BooleanWitness){evaluation->frame, evaluation->result.temporary};
    }
    return !state->reject_scalar;
}

static bool range(void *user, const CgenScalarRange *observation)
{
    ObserverState *state = user;
    assert(observation->site && observation->value.temporary);
    RangeWitness *grown = worklist_reserve(state->witnesses, &state->capacity,
        state->ranges, 1, sizeof(*grown));
    if (!grown) return false;
    state->witnesses = grown;
    state->assignments += observation->purpose == CGEN_RANGE_ASSIGNMENT;
    state->case_labels += observation->purpose == CGEN_RANGE_CASE_LABEL;
    grown[state->ranges++] = (RangeWitness){observation->site->span,
        observation->value, observation->lower, observation->upper};
    return !state->reject_range;
}

static bool control(void *user, const CgenControl *observation)
{
    ObserverState *state = user;
    state->controls++;
    if (observation->condition) {
        bool found = false;
        for (size_t i = 0; i < state->boolean_count; i++)
            found |= state->booleans[i].frame == observation->frame &&
                state->booleans[i].temporary == observation->condition;
        assert(found); /* Guard uses an observed result, not a second evaluation. */
    }
    if (observation->kind == CGEN_IF_BEGIN || observation->kind == CGEN_LOGICAL_BEGIN) {
        ControlWitness *grown = worklist_reserve(state->control_stack, &state->control_capacity,
            state->depth, 1, sizeof(*grown));
        if (!grown) return false;
        state->control_stack = grown;
        grown[state->depth++] = (ControlWitness){.kind = observation->kind, .frame = observation->frame};
    } else {
        assert(state->depth);
        ControlWitness *top = &state->control_stack[state->depth - 1];
        assert(top->frame == observation->frame);
        if (observation->kind == CGEN_BRANCH_BEGIN) {
            assert(top->kind == CGEN_IF_BEGIN && !top->branch);
            top->branch = true; top->condition = observation->condition;
        } else if (observation->kind == CGEN_BRANCH_END) {
            assert(top->kind == CGEN_IF_BEGIN && top->branch && top->condition == observation->condition);
            top->branch = false;
        } else {
            assert(!top->branch);
            assert((observation->kind == CGEN_IF_END && top->kind == CGEN_IF_BEGIN) ||
                (observation->kind == CGEN_LOGICAL_END && top->kind == CGEN_LOGICAL_BEGIN));
            state->depth--;
        }
    }
    return !state->reject_control;
}

static char *contents(FILE *stream)
{
    assert(fflush(stream) == 0 && fseek(stream, 0, SEEK_END) == 0);
    long end = ftell(stream); assert(end >= 0);
    char *text = malloc((size_t)end + 1); assert(text);
    rewind(stream);
    assert(fread(text, 1, (size_t)end, stream) == (size_t)end);
    text[end] = 0;
    return text;
}

static void verify_ranges(const ObserverState *state, const char *text)
{
    for (size_t i = 0; i < state->ranges; i++) {
        const RangeWitness *witness = &state->witnesses[i];
        char needle[256];
        snprintf(needle, sizeof needle, ", (uint64_t)euc_t_%zu, %s, (uint64_t)",
            witness->value.temporary, witness->value.is_unsigned ? "true" : "false");
        assert(strstr(text, needle));
        if (witness->lower.temporary && witness->upper.temporary) {
            static const char *const comparisons[] = {"signed", "signed_unsigned",
                "unsigned_signed", "unsigned"};
            snprintf(needle, sizeof needle, "euc_compare_%s(euc_t_%zu, euc_t_%zu) < 0 || "
                "euc_compare_%s(euc_t_%zu, euc_t_%zu) > 0",
                comparisons[2 * witness->value.is_unsigned + witness->lower.is_unsigned],
                witness->value.temporary, witness->lower.temporary,
                comparisons[2 * witness->value.is_unsigned + witness->upper.is_unsigned],
                witness->value.temporary, witness->upper.temporary);
            assert(strstr(text, needle));
        } else {
            assert(!witness->lower.temporary && !witness->upper.temporary);
            assert(witness->lower.literal.kind != CONSTANT_UNKNOWN &&
                witness->upper.literal.kind != CONSTANT_UNKNOWN);
        }
    }
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    bool checks = strcmp(argv[3], "unchecked") != 0;
    bool rejected = !strncmp(argv[3], "reject-", 7);
    FILE *diagnostics = tmpfile(), *output = fopen(argv[2], "wb+");
    assert(diagnostics && output);
    ProgramContext program; program_context_init(&program, diagnostics);
    SemanticContext semantic = {0};
    bool ok = program_load(&program, argv[1]) != NULL;
    if (ok) ok = semantic_init(&semantic, diagnostics);
    if (ok) ok = semantic_check_ast(&semantic, program.program);
    if (ok) ok = semantic_resolve_names(&semantic);
    if (ok) ok = semantic_check_expressions(&semantic);
    if (!ok) {
        char *message = contents(diagnostics); fputs(message, stderr); free(message);
    }
    assert(ok);
    ObserverState state = {.reject_scalar = !strcmp(argv[3], "reject-scalar"),
        .reject_range = !strcmp(argv[3], "reject-range"),
        .reject_control = !strcmp(argv[3], "reject-control")};
    CgenObserver observer = {.user = &state, .scalar_evaluation = scalar,
        .scalar_range = range, .control = control};
    bool observed = strcmp(argv[3], "baseline") && strcmp(argv[3], "baseline-unchecked");
    if (!strcmp(argv[3], "baseline-unchecked")) checks = false;
    ok = observed ? cgen_program_observed(&semantic, output, NULL, checks, &observer) :
        cgen_program(&semantic, output, NULL, checks);
    char *text = contents(output);
    if (rejected) {
        assert(!ok && semantic.diagnostics.errors == 1 && !*text);
        char *message = contents(diagnostics);
        assert(strstr(message, ": error: cannot record generated "));
        assert(strstr(message, argv[1]));
        free(message);
    } else {
        if (!ok) {
            char *message = contents(diagnostics); fputs(message, stderr); free(message);
        }
        assert(ok && !semantic.diagnostics.errors);
        if (observed) {
            assert(state.scalars);
            if (state.depth || (checks && !state.controls))
                fprintf(stderr, "%s: %zu open controls, %zu transitions\n", argv[3], state.depth, state.controls);
            assert(!state.depth && (!checks || state.controls));
            if (!checks) assert(!state.ranges);
            verify_ranges(&state, text);
        }
    }
    printf("%zu scalar observations, %zu range observations, %zu unsigned results\n",
        state.scalars, state.ranges, state.unsigned_values);
    printf("%zu assignment ranges, %zu case-label ranges, %zu control transitions\n",
        state.assignments, state.case_labels, state.controls);
    free(text); free(state.witnesses);
    free(state.control_stack); free(state.booleans);
    semantic_destroy(&semantic);
    program_context_destroy(&program);
    assert(fclose(output) == 0 && fclose(diagnostics) == 0);
    return 0;
}
