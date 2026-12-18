#ifndef EUCLID_CGEN_INTERNAL_H
#define EUCLID_CGEN_INTERNAL_H

/* Private code generation state. The public entry remains cgen.h. */
#include "cgen.h"
#include "cgen_observer.h"
#include "record_model.h"
#include "cgen_value.h"
#include "set_values.h"
#include "ast_nodes.h"
#include "machine_layout.h"

typedef struct Routine Routine;
typedef struct ReceiverCapture ReceiverCapture;
typedef struct TypeContext TypeContext;
typedef struct ModuleNamespace ModuleNamespace;
typedef struct ModuleInstance ModuleInstance;
typedef struct ModuleCleanup ModuleCleanup;
typedef struct TypeValue TypeValue;
typedef struct ScalarBindingBounds ScalarBindingBounds;
typedef struct DefinitionKey DefinitionKey;
typedef struct CollectionClosureInput CollectionClosureInput;
typedef struct CollectionCondition CollectionCondition;
typedef struct RoutineVariant RoutineVariant;
typedef struct ModuleReferenceContext ModuleReferenceContext;
typedef struct ModuleFreezeRoutine ModuleFreezeRoutine;
typedef struct ZoneAdapter ZoneAdapter;
typedef struct CollectionCapture CollectionCapture;
typedef struct BoundCounter BoundCounter;
typedef struct BoundCounterUse BoundCounterUse;
typedef struct RecordLayout RecordLayout;
typedef struct ModuleMachineLayout ModuleMachineLayout;
typedef struct ArrayLayout ArrayLayout;
typedef struct PointerCollection PointerCollection;
typedef struct RecordField {
    const RecordComponent *component;
    ModuleNamespace *native;
    bool is_unsigned, runtime_initializer, runtime_constant, shared_constant;
    ConstantValue constant, initial;
    AstNode *initializer;
    char *initial_data;
    size_t component_index, index, slot, flags;
    size_t machine_at;
    MachineSpan machine_span;
    AstNode *machine_bits;
    ArrayLayout *array;
    struct RecordField *next;
} RecordField;

typedef struct RecordDependency {
    AstNode *name;
    AstNode *binding_source; /* Immutable input retaining a component alias. */
    ExpressionType type;
    ArrayLayout *array;
    ModuleInstance *module;
    TypeValue *types;
    size_t id;
    bool is_unsigned, capture_type, shared;
    struct RecordDependency *next;
} RecordDependency;

typedef struct RecordCall {
    AstNode *name;
    struct RecordCall *next;
} RecordCall;

typedef struct VariantFamily {
    AstNode *origin, *shape;
    size_t id;
    struct VariantFamily *next;
    bool emitted;
} VariantFamily;

struct RecordLayout {
    const RecordTemplate *definition;
    RecordField *fields;
    RecordDependency *dependencies;
    RecordCall *calls;
    RecordLayout *canonical, *next;
    Routine *type_owner;
    size_t id, flags, storage, size, alignment;
    bool packed, building, defaults, runtime_defaults, runtime_constants, helpers_emitted;
    bool dynamic, machine, inline_defaults, native_components, measure_prepared;
    unsigned literal_layout, argument_layout;
    size_t variant_family;
    char native_name[48];
};

typedef struct StringData {
    ConstantValue value;
    size_t id, length;
    struct StringData *next;
} StringData;

typedef struct Variable {
    Symbol *symbol;
    ExpressionType type;
    size_t id, runtime_value, write_hook, alias_id;
    size_t reference_origin; /* Frozen collection ancestry of a borrowed scalar. */
    AstNode *site;
    bool is_unsigned;
    bool initialized, track_initialization;
    bool global, captured;
    bool reference, readonly, environment, definition_identity, argument_snapshot;
    bool shared;
    bool external_storage;
    struct AggregateStorage *array;
    ConstantValue element_index;
    bool index_known;
    Routine *owner;
    ModuleNamespace *module;
    ModuleInstance *receiver;
    AstNode *implicit_marker;
    ScalarBindingBounds *binding_bounds;
    RecordField *field;
    struct Variable *next;
} Variable;

typedef struct PointerCollectionOwner {
    AstNode *object;
    struct PointerCollectionOwner *next;
} PointerCollectionOwner;

/* Compiler-only reference to the collection selected by a type declaration. */
struct PointerCollection {
    AstNode *declaration, *type, *expression;
    AstNode name, storage;
    Symbol symbol;
    Variable *slot;
    PointerCollectionOwner *owners;
    struct ModuleBindingOwner *context;
    PointerCollection *next;
};

struct DefinitionKey {
    Symbol *prototype;
    AstNode *declaration;
    Symbol capture;
    AstNode name, scalar_argument, scalar_type;
    Variable *value;
    DefinitionKey *next;
};

typedef struct Binding {
    Symbol *symbol;
    Variable *target;
    struct Binding *next;
} Binding;

struct ArrayLayout {
    ExpressionType index, element;
    AstNode *element_syntax;
    AstNode *module_syntax;
    AstNode *type_receiver, *type_owner; /* First selected alias in the saved owner path. */
    size_t type_components;
    ConstantValue lower, upper;
    size_t count, length;
    bool is_unsigned, char_gap, packed, dynamic, variable_bounds;
    AstNode *lower_expression, *upper_expression, *index_receiver;
    size_t runtime_id, lower_value, upper_value;
    bool lower_unsigned, upper_unsigned;
    RoutineVariant *record_context; /* Saved native input layouts; no runtime ownership. */
    struct AggregateStorage *binding_owner;
    struct ArrayLayout *child, *next_allocated;
};

typedef struct AggregateStorage {
    Symbol *symbol;
    AstNode *type_syntax; /* Visible domain retained alongside the native layout. */
    ArrayLayout layout;
    ExpressionType declared_element;
    TypeValue *types;
    RecordField *field;
    size_t id;
    size_t record_type;
    /* Formal type environments and actual payload layouts may differ. */
    size_t payload_type;
    size_t runtime_value, write_hook;
    bool global, literal, reference, readonly, value_parameter, temporary, captured, binding;
    bool argument_snapshot, initialized;
    bool profile_arguments;
    bool external_storage;
    bool view, offset_known;
    size_t shared_binding, context_hold;
    size_t offset, memory_scope;
    size_t memory_owner; /* Runtime scope pointer for a borrowed value. */
    struct AggregateStorage *root;
    Routine *owner;
    ModuleNamespace *module;
    ModuleInstance *element_type, *value_owner;
    struct AggregateStorage *next;
} AggregateStorage;

typedef enum ValueTransferMode {
    VALUE_ASSIGNMENT, VALUE_ARGUMENT, VALUE_COMPARISON, VALUE_DEPENDENT_ARGUMENT,
    VALUE_CONSTANT, VALUE_MODULE_ARGUMENT
} ValueTransferMode;

/* A value carries its saved type context; a formal obtains that context from
 * the callee's closure and the already evaluated preceding arguments. */
typedef struct ModuleTypeOperand {
    AstNode *value;
    ModuleInstance *environment;
    Routine *callee;
    bool contracts_only;
} ModuleTypeOperand;

/* Selected once, after the source and formal interface are known. */
typedef enum ArgumentPassing {
    ARGUMENT_SCALAR_VALUE, ARGUMENT_SCALAR_REFERENCE,
    ARGUMENT_AGGREGATE_REFERENCE, ARGUMENT_MODULE_REFERENCE, ARGUMENT_MODULE_COPY, ARGUMENT_REUSE,
    ARGUMENT_NATIVE_COPY, ARGUMENT_DYNAMIC_COPY, ARGUMENT_DESCRIBED_COPY
} ArgumentPassing;

typedef struct Argument {
    ArgumentPassing passing;
    size_t value, memory_scope, record_type, context_hold;
    size_t pointer_identity;
    Variable *reference;
    AggregateStorage *array, *bound_view;
    ModuleInstance *module;
    TypeValue *types;
    bool writable, is_unsigned;
    AstNode *site;
} Argument;

typedef struct Parameter {
    AstNode *name, *type_syntax;
    TypeValue *types;
    Variable *variable;
    AggregateStorage *array;
    ModuleInstance *module;
    bool writable, module_value;
    struct Parameter *next;
} Parameter;

typedef struct ReferencePlace {
    ModuleInstance *module;
    ValuePlace native;
} ReferencePlace;

typedef struct Capture {
    Symbol *symbol;
    ValuePlace place;
    bool writable;
    struct Capture *next;
} Capture;

typedef struct CallEdge {
    Routine *callee;
    ModuleNamespace *definition;
    /* Definition inputs supplied by a retained qualifier, not the caller. */
    ModuleNamespace *retained_definition;
    bool implicit_receiver, constructor_environment, lexical_captures;
    struct CallEdge *next;
} CallEdge;

typedef struct ModuleCapture {
    ModuleInstance *instance;
    bool definition_only, borrowed;
    struct ModuleCapture *next;
} ModuleCapture;

typedef enum ResultPassing {
    RESULT_NONE, RESULT_SCALAR, RESULT_NATIVE_AGGREGATE,
    RESULT_DYNAMIC_AGGREGATE, RESULT_DESCRIBED_AGGREGATE, RESULT_MODULE
} ResultPassing;

struct Routine {
    ResultPassing result_passing;
    Symbol *symbol;
    size_t id, parameter_count;
    ExpressionType result_type;
    bool result_unsigned;
    Variable *result;
    AggregateStorage *array_result;
    ModuleInstance *module_result;
    Parameter *parameters;
    Capture *captures;
    ModuleCapture *module_captures;
    ReceiverCapture *receivers;
    ModuleNamespace *module;
    bool needs_receiver;
    ModuleNamespace *check_module, *invariant_module;
    CallEdge *calls;
    Routine *next;
};

struct ZoneAdapter {
    size_t id;
    ModuleNamespace *module;
    ModuleReferenceContext *context;
    AstNode *site;
    bool emitted;
    ZoneAdapter *next;
};

typedef struct ModuleReferenceBinding {
    ModuleInstance *instance;
    ModuleNamespace *module;
    Symbol *identity;
    ModuleReferenceContext *context;
    AggregateStorage *array;
    ExpressionType element;
    RoutineVariant *record_context;
} ModuleReferenceBinding;

typedef enum ModuleAddressKind {
    MODULE_ADDRESS_NONE, MODULE_ADDRESS_RESULT, MODULE_ADDRESS_ENTRY,
    MODULE_ADDRESS_SELF, MODULE_ADDRESS_OUTER, MODULE_ADDRESS_FIELD,
    MODULE_ADDRESS_PARENT, MODULE_ADDRESS_LOCAL, MODULE_ADDRESS_POINTER
} ModuleAddressKind;

typedef struct ModulePlace {
    ModuleInstance *storage;
    ModuleNamespace *module;
    Symbol *identity;
    ModuleReferenceContext *context;
    ModuleAddressKind address;
} ModulePlace;

struct ModuleReferenceContext {
    ModuleNamespace *module;
    ModuleReferenceContext *parent, *next;
    size_t count, inputs;
    size_t write_check, checker;
    ModuleReferenceBinding *bindings;
};

struct RoutineVariant {
    Routine *routine;
    size_t id, count;
    ModuleReferenceBinding *bindings;
    ModuleReferenceContext *receiver_context;
    struct IntegerRepresentation *integers;
    bool copied_import, emitted;
    RoutineVariant *next;
};

typedef struct IntegerRepresentation {
    Variable *variable;
    bool is_unsigned;
    struct IntegerRepresentation *next;
} IntegerRepresentation;

typedef enum ModuleHelperKind {
    MODULE_FREEZE_HELPER, MODULE_SHARED_HELPER, MODULE_NATIVE_HELPER,
    MODULE_DEFINITION_HELPER, MODULE_ARRAY_CONTEXT_HELPER, MODULE_EXTERNAL_HELPER, MODULE_MEASURE_HELPER
} ModuleHelperKind;

struct ModuleFreezeRoutine {
    bool shared, freeze, native, array_contexts, definition, external, measure;
    unsigned emitted;
    ModuleNamespace *module;
    ModuleReferenceContext *context;
    size_t id;
    Routine routine;
    Symbol source_symbol, target_symbol, symbol;
    AstNode source, target, declaration, site, source_declaration, target_declaration;
    ModuleInstance *from, *to;
    ModuleFreezeRoutine *next;
};

typedef enum AggregateLifecycleOperation {
    AGGREGATE_RETAIN, AGGREGATE_RELEASE, AGGREGATE_FINALIZE
} AggregateLifecycleOperation;

typedef enum CleanupKind {
    CLEANUP_POINTER_CELL, CLEANUP_POINTER_TEMPORARY, CLEANUP_AGGREGATE,
    CLEANUP_MODULE, CLEANUP_SHARED_BINDING, CLEANUP_CONTEXT_HOLD, CLEANUP_POINTER_CONTEXT
} CleanupKind;

typedef struct ValueCleanup {
    CleanupKind kind;
    ModuleInstance *module;
    Variable *scalar;
    AggregateStorage *aggregate;
    size_t temporary, shared_binding, context_hold, order;
    bool ephemeral, consumed;
    struct ValueCleanup *next, *allocated_next;
} ValueCleanup;

typedef struct CleanupScope {
    size_t id, loop_depth;
    bool allocated;
    size_t variant_guard;
    AstNode *variant_site;
    ModuleCleanup *modules;
    ValueCleanup *values;
    struct CleanupScope *parent;
} CleanupScope;

struct TypeValue {
    Symbol *formal, *proxy;
    AstNode *argument;
    AstNode selected_argument; /* Borrow a saved exporting module input. */
    DefinitionKey *definition_key;
    AstNode *definition_receiver;
    ExpressionType type;
    Variable *implicit;
    AggregateStorage *aggregate;
    ModuleInstance *module, *module_slot;
    AstNode constant_declaration, constant_name;
    Symbol constant_symbol;
    size_t id, shared_binding, owned_temporary;
    size_t descriptor; /* Completed scalar type, including its pointer collection. */
    /* Compiler-only location of a frozen definition input. */
    Routine *evaluated_by;
    size_t value_scope, evaluation;
    bool is_unsigned, binding_owner, profile_binding;
    TypeValue *next, *next_allocated;
};

typedef struct CallBinding {
    Symbol *symbol;
    size_t value, shared_binding;
    size_t pointer_identity, pointer_collection;
    bool is_unsigned;
    AggregateStorage *array;
    ModuleInstance *module;
    struct CallBinding *next;
} CallBinding;

typedef AstNodes NodeStack;

/* A module definition owns type-level constants. Instance storage and its
 * actions are separate; seeing a library definition never starts it. */
typedef struct ModuleAction {
    AstNode declaration, name, empty_body;
    Symbol symbol;
    Routine *routine;
} ModuleAction;

struct ReceiverCapture {
    ModuleNamespace *module;
    struct ReceiverCapture *next;
};

typedef struct ModuleContract {
    Symbol *formal;
    Variable *sample;
    Symbol *input;
    ExpressionType type;
    size_t id;
    struct ModuleContract *next;
} ModuleContract;

typedef struct ModuleBindingOwner {
    AstNode *binding, *declaration;
    Symbol *symbol;
    ModuleNamespace *module;
    size_t id, index;
    bool context;
    struct ModuleBindingOwner *next;
} ModuleBindingOwner;

typedef struct SavedModuleReceiver {
    ModuleInstance *instance;
    Symbol symbol;
    AstNode declaration, name;
} SavedModuleReceiver;

typedef struct ModuleIntermediateReceiver {
    AstNode *receiver;
    ModuleNamespace *module;
    SavedModuleReceiver saved;
    struct ModuleIntermediateReceiver *next;
} ModuleIntermediateReceiver;

typedef struct DefinitionInput {
    AstNode *declaration;
    ModuleNamespace *provider;
    ModuleInstance *retained;
    bool body, exported;
} DefinitionInput;

typedef struct DefinitionPlan {
    DefinitionInput *inputs;
    size_t arguments, count;
    bool ready;
} DefinitionPlan;

typedef struct ModuleFrameField {
    char type[128], name[64], role[64];
    Symbol *origin, *provider;
    Symbol **record_path;
    size_t record_depth;
    RecordLayout *record;
    ModuleNamespace *native;
    struct ModuleFrameField *source;
    size_t id, count, index;
    bool argument_alias;
    struct ModuleFrameField *next;
} ModuleFrameField;

struct ModuleNamespace {
    AstNode *type, *declaration;
    AstNode *application, *definition_receiver, *owner_expression;
    SavedModuleReceiver owner_receiver, environment_receiver;
    ModuleIntermediateReceiver *intermediate_receivers;
    AstNode anonymous_declaration, anonymous_name;
    Symbol anonymous_symbol, *original_type_symbol;
    ModuleNamespace *definition_namespace, *definition_owner_namespace, *qualifier_namespace;
    DefinitionKey *definition_key;
    size_t id;
    size_t write_check;
    char native_name[48];
    ModuleNamespace *frame;
    ModuleFrameField *frame_fields;
    bool frame_invalid, frame_prepared, frame_building;
    bool prepared, memory, result_storage, layout_building, layout_emitted, shared_contexts, record_component, definition_context;
    bool measure_context, measure_layout;
    size_t external_identity;
    ModuleAction initial, final, invariant;
    ReceiverCapture *receivers;
    ModuleCapture *type_captures;
    ModuleContract *contracts;
    ModuleBindingOwner *binding_owners;
    DefinitionPlan definition;
    Capture *environment;
    ModuleCapture *environment_modules;
    struct ModuleNamespace *next;
};

typedef enum {
    MODULE_CHILD, MODULE_TYPE_ENV, MODULE_CAPTURE_ENV
} ModuleFieldKind;

struct ModuleInstance {
    Symbol *symbol;
    ModuleNamespace *module;
    ModuleNamespace *declared_module;
    ModuleNamespace *constant_type;
    Symbol *identity;
    ModuleReferenceContext *context;
    ModuleNamespace *parent;
    ModuleInstance *receiver, *field, *type_owner, *type_environment;
    ModuleInstance *result_environment, *result_owner;
    AstNode *type_receiver;
    Routine *owner;
    size_t id, hook_capacity, access_hook;
    bool reference;
    bool self, result, snapshot, shared_binding;
    bool argument_snapshot, initialized, profile_slot;
    bool definition_only; /* A component type has inputs but no module payload. */
    bool stored_type; /* type_environment supplies the complete frozen type. */
    Symbol *array_symbol;
    AggregateStorage *value_array, *profile_array;
    AstNode *array_type;
    AstNode *result_site;
    size_t result_epoch;
    ModuleFieldKind field_kind;
    struct ModuleInstance *next;
};

typedef struct ModuleArrayElementView {
    ModuleInstance instance; /* First member: the instance list owns this allocation. */
    Symbol symbol;
    AstNode name, declaration;
} ModuleArrayElementView;

struct TypeContext {
    ModuleInstance *instance;
    struct TypeContext *parent;
};

struct ModuleCleanup {
    ModuleInstance *instance;
    AggregateStorage *array;
    bool snapshot;
    size_t order;
    struct ModuleCleanup *next, *next_allocated;
};

typedef struct ScalarBounds {
    AstNode *range;
    Routine *owner;
    size_t epoch, lower, upper;
    Variable *lower_profile, *upper_profile;
    bool lower_unsigned, upper_unsigned;
    struct ScalarBounds *next;
} ScalarBounds;

struct ScalarBindingBounds {
    AstNode *range; /* Stored bounds of a named type, including opaque inputs. */
    bool value_profile;
    TypeValue *types;
    size_t memory_scope;
    Symbol *alias;
    Symbol symbols[2];
    AstNode declarations[2], names[2];
    Variable *values[2], *slot;
    ScalarBindingBounds *next;
};

typedef struct DefinitionContext {
    ModuleInstance *environment;
    ModuleInstance *owner;
} DefinitionContext;

typedef struct SetLayout {
    SetDomain domain;
    char native_name[64];
    bool reader;
    struct SetLayout *next;
} SetLayout;

/* A scalar temporary may retain a numeric pointer type identity even when
 * the described source storage or its type metadata is no longer live. */
typedef struct ScalarResult {
    /* pointer_identity names an emitted uint64_t, not a runtime object. */
    size_t value, pointer_identity;
    size_t pointer_collection;
    /* Reuse a scalar read's frozen bounds without reevaluating its actual. */
    Variable *source;
} ScalarResult;

typedef struct Generator {
    SemanticContext *context;
    const CgenObserver *observer;
    FILE *out;
    FILE *globals, *functions;
    Variable *variables;
    SetLayout *sets;
    Binding *bindings;
    AggregateStorage *aggregates;
    ArrayLayout *layouts;
    RecordLayout *records;
    RecordTemplate *record_templates;
    VariantFamily *variant_families;
    Routine *routines, *current;
    ModuleNamespace *modules;
    ModuleMachineLayout *machine_modules;
    ModuleInstance *instances, *entry_instance;
    TypeContext *type_context;
    DefinitionContext definition;
    AstNode *type_site;
    ModuleCleanup *module_cleanups;
    AstNode *entry_module;
    AstNodes definitions;
    CollectionClosureInput *collection_closure_inputs;
    CollectionCondition *collection_conditions;
    AstNode *collection_condition_object;
    AstNodes *collection_executed_conditions;
    bool collection_validator;
    size_t expression_depth;
    StringData *strings;
    size_t serial, loops, result_epoch, result_generation;
    ScalarResult last_read, expression_result;
    CleanupScope *cleanup;
    ValueCleanup *value_cleanups;
    BoundCounter *bound_counters, *binding_counter;
    BoundCounterUse *bound_counter_uses;
    AstNode *binding_object;
    PointerCollection *binding_collection;
    ModuleBindingOwner *binding_owner;
    CallBinding *call_bindings;
    TypeValue *type_values;
    ScalarBounds *scalar_bounds;
    ScalarBindingBounds *binding_bounds;
    Routine *range_callee;
    PointerCollection *pointer_collections;
    DefinitionKey *definition_keys;
    RoutineVariant *variants, *last_variant, *current_variant;
    ModuleReferenceContext *reference_contexts;
    const ModuleReferenceBinding *native_bindings;
    size_t native_binding_count;
    ModuleFreezeRoutine *freezers, *last_freezer;
    ZoneAdapter *zones;
    CollectionCapture *collection_capture;
    ModuleInstance *allocation_environment;
    SourceSpan native_callback_source;
    size_t snapshot_relocations;
    size_t module_transfer;
    bool failed, write_hooks, defer_module_checks, private_operations, transient_type_context;
    bool value_read_handled;
    const char *copy_policy;
    AstNode *operation_site, *reference_site;
    bool open_type_context;
    bool last_unsigned;
    bool global_declarations, multiple_entry_instances, borrowed_values;
    Symbol *argument_projection_symbol;
    size_t argument_projection_parent;
    bool recording_module_frame;
    bool uses_output, uses_file_data, uses_collection_runtime, uses_record_runtime, uses_external_bindings, emit_type_environment, initializer_context, routines_ready;
    bool uses_fixed_types;
    bool uses_pointer_converters, pointer_converter_types;
    bool checks;
    bool metadata_replay;
} Generator;

/* Stop at pointers: their object layouts have independent ownership.
 * Component names carry the resolved type, including inferred constants. */
typedef enum OwnedValueKind {
    OWNED_VALUES, OWNED_CONTEXTS, OWNED_FINAL_ACTIONS, OWNED_COLLECTION_STATE, OWNED_MODULE_VALUES
} OwnedValueKind;

typedef enum InterfaceOutput {
    INTERFACE_DECLARATION, INTERFACE_ARGUMENT, INTERFACE_LOCAL
} InterfaceOutput;

typedef enum ExprStage {
    EXPR_START, EXPR_OPERAND, EXPR_RIGHT_OPERAND, EXPR_ARGUMENTS,
    EXPR_ARGUMENT_VALUE, EXPR_ARRAY_INDEX, EXPR_ARRAY_RECEIVER, EXPR_SUBSTITUTION, EXPR_CONVERTER,
    EXPR_SCALAR_RECEIVER, EXPR_SCALAR_FIRST, EXPR_SCALAR_SECOND,
    EXPR_REAL_FIRST, EXPR_REAL_SECOND
} ExprStage;

typedef struct ExprFrame {
    AstNode *node;
    ExpressionType type;
    ExprStage stage;
    size_t left, result, left_pointer_identity;
    Variable *left_source;
    Variable *scalar_receiver;
    bool shortcut, conditional;
    bool left_unsigned, converter_pointers;
    Routine *callee;
    Parameter *parameter;
    AstNode *actual;
    Argument *arguments;
    size_t argument_index;
    AggregateStorage *selected_array;
    ValueCleanup *argument_pointers;
    ValueCleanup *shortcut_pointers;
} ExprFrame;

enum { OVERLAP_NO, OVERLAP_YES, OVERLAP_RUNTIME };

typedef enum ScalarConstantBounds {
    SCALAR_CONSTANT_VALID, SCALAR_CONSTANT_NATIVE_LIMIT,
    SCALAR_CONSTANT_UNKNOWN_RANGE, SCALAR_CONSTANT_OUTSIDE_RANGE
} ScalarConstantBounds;

typedef enum RecordEquality { RECORD_EXACT, RECORD_POSSIBLE, RECORD_ASSIGNABLE, RECORD_STORAGE, RECORD_FRAME } RecordEquality;

/* The same component sequence drives validation and both output forms.
 * Parenthesized singletons consume one grouping level, explicit lists reset it.
 * This is a borrowed compiler view; it allocates no literal tree or payload. */
typedef struct LiteralSequence {
    AstNode *items;
    unsigned child_grouping;
    bool list;
} LiteralSequence;

/* The compiler first compares expanded basic definitions. Descriptors then
 * check frozen values and carry concrete layouts. Fixed records retain
 * native offsets; dynamic records use the runtime structure layout. */
typedef struct RecordTypeEmission {
    RecordLayout *layout;
    size_t id;
    bool environment, scalar_parameters;
    AggregateStorage *source;
    struct RecordTypeEmission *next;
} RecordTypeEmission;

/* One operation owns its memo list and restores the enclosing output mode.
 * Nested operations have separate lists; recursive descriptors share this one. */
typedef struct RecordEmission {
    RecordTypeEmission *types;
    bool previous_environment;
} RecordEmission;

typedef enum ModuleEnvironmentMode { MODULE_ENV_FIELDS, MODULE_ENV_STORE, MODULE_ENV_LOAD } ModuleEnvironmentMode;

/* One shared marker lets native callbacks forward their caller location. */
extern const char cgen_native_callback_location[];

void cgen_error(Generator *g, AstNode *n, const char *message);
void cgen_error_report(Generator *g, AstNode *n, DiagnosticReportSection section, const char *message);
void cgen_observe_scalar(Generator *g, AstNode *site, ExpressionType type,
    size_t value, bool is_unsigned, bool discarded);
void cgen_observe_range(Generator *g, AstNode *site, AstNode *domain,
    CgenScalarOperand value, CgenScalarOperand lower, CgenScalarOperand upper,
    CgenRangePurpose purpose);
void cgen_observe_control(Generator *g, AstNode *site, CgenControlKind kind,
    size_t condition, bool positive);
/* Depth is zero-based. This is a compiler budget, not a type-cycle check. */
SourceSpan cgen_scope_end(SourceSpan span);
void cgen_quoted(FILE *out, const char *s);
void cgen_location(Generator *g, SourceSpan span);
bool cgen_checks_enabled(Generator *g, AstNode *site);
bool cgen_value_read_checks_enabled(Generator *g, AstNode *site);
void cgen_value_read_location(Generator *g, AstNode *site, SourceSpan span);
void cgen_checking_location(Generator *g, AstNode *site, SourceSpan span);
void cgen_push_node(Generator *g, NodeStack *stack, AstNode *node);
void cgen_push_children(Generator *g, NodeStack *stack, AstNode *node);
void cgen_copy_output(Generator *g, FILE *input, FILE *output, AstNode *root);

#endif
