#ifndef AST_H
#define AST_H

typedef enum {
    NODE_PROGRAM,
    NODE_INCLUDE,
    NODE_CPP_INCLUDE,
    NODE_CLASS,
    NODE_METHOD,
    NODE_FUNC,
    NODE_FIELD,
    NODE_VAR_DECL,
    NODE_RETURN,
    NODE_BINARY_OP,
    NODE_UNARY_OP,
    NODE_LITERAL,
    NODE_IDENTIFIER,
    NODE_MEMBER_ACCESS,
    NODE_MEMBER_ASSIGN,
    NODE_METHOD_CALL,
    NODE_FUNC_CALL,
    NODE_NEW,
    NODE_IF,
    NODE_WHILE,
    NODE_FOR,
    NODE_FOR_IN,
    NODE_BREAK,
    NODE_CONTINUE,
    NODE_ASSIGN,
    NODE_COMPOUND_ASSIGN,
    NODE_INTERP_STRING,
    NODE_ARRAY_LITERAL,
    NODE_INDEX,
    NODE_INDEX_ASSIGN,
    NODE_ASM_BLOCK,
    NODE_UNSAFE,    /* unsafe { ... } block */
    NODE_ENUM,      /* enum Color { Red, Green, Blue } */
    NODE_SWITCH,    /* switch (expr) { case v: { } ... default: { } } */
    NODE_CASE,      /* one arm of a switch: case value: { body } or default: { body } */
    NODE_STATIC_VAR, /* static type name = expr; top-level mutable global */
    NODE_STRUCT_LITERAL, /* ClassName { field: value, ... } stack-allocated struct */
    NODE_MODULE,      /* module Name { ... } */
    NODE_TERNARY,     /* cond ? then : else */
    NODE_DEFER,       /* defer stmt;  /  defer { ... } - runs when the function returns */
    NODE_TEMP_REF,    /* lowering-only: an already-evaluated IR temp (see lower_hoist_compound) */
    NODE_TUPLE,       /* (a, b, ...) - becomes a struct literal of a generated __tuple class */
    NODE_TRY,         /* try f() - unwrap a (T, Error?) result or return the error early */
    NODE_SPLICE,
    NODE_LAMBDA,      /* fn(int x) -> int { ... } - a closure expression */      /* parser-only: several statements standing in for one (see stmt_list) */
} NodeType;

typedef enum {
    TYPE_SIMPLE,   /* int, str, bool, void, Error, ClassName */
    TYPE_ARRAY,    /* array<T> or array<T, N> */
    TYPE_MULTI,    /* multi<A | B | ...> or multi<any> with optional N */
    /* (no tuple type — removed, was unimplemented) */
TYPE_REF,
TYPE_RAWPTR,
} TypeKind;

typedef struct Type {
    TypeKind kind;
    int nullable;
    /* TYPE_SIMPLE */
    char *name;
    /* TYPE_ARRAY / TYPE_MULTI */
    struct Type *elem_types;  /* array of element types */
    int elem_type_count;
    int is_any;               /* multi<any> */
    int fixed_size;           /* 0 = flexible, >0 = fixed */
    /* Function pointer type `fn(A, B) -> R`: a TYPE_SIMPLE "usize" (so every
       later pass that only knows addresses keeps working) with is_fn set;
       elem_types/elem_type_count hold the parameter types, fn_ret the result. */
    int is_fn;
    struct Type *fn_ret;
    /* Generic instantiation `Foo<int, str>` before monomorphization rewrites
       it to a plain TYPE_SIMPLE with a mangled name. */
    struct Type *type_args;
    int type_arg_count;
} Type;

/* from_include: this declaration arrived through an `include`, rather than
   from the file the user actually asked to compile. Only meaningful on
   top-level declarations. It's what tells unused-code elimination which
   functions it is allowed to throw away — see opt_strip_unreachable(). */
typedef struct ASTNode {
    NodeType type;
    Type     resolved_type;
    int      from_include;
    /* 1-based source line, stamped at construction (see zero_resolved_type in
       ast.c). 0 means unknown. Needed by the LSP to place diagnostics, and by
       the CLI so errors stop reporting themselves as "file:0:". */
    int      line;
    /* Exact source span, from the parser's location tracking: the node starts
       at (line, col) and ends at (end_line, end_col); columns are 0-based and
       end_col is one past the last character. line == 0 means unknown. */
    int      col, end_line, end_col;
} ASTNode;

typedef struct {
    ASTNode base;
    char **paths;
    int path_count;
} IncludeNode;

typedef struct {
    ASTNode base;
    Type field_type;
    char *name;
    int is_public;
    int is_private; /* written `private`, not just defaulted */
} FieldNode;

typedef struct {
    ASTNode base;
    Type return_type;
    char *name;
    ASTNode **params;
    int param_count;
    ASTNode **body;
    int body_count;
    int is_naked; /* 1 = naked function (no prologue/epilogue) */
    char **type_params; /* `T map<U>(...)`: a generic method (a template until mono expands it) */
    int type_param_count;
} MethodNode;

typedef struct {
    ASTNode base;
    Type return_type;
    char *name;
    ASTNode **params;
    int param_count;
    ASTNode **body;
    int body_count;
    int is_naked;       /* 1 = naked function (no prologue/epilogue) */
    int is_public;      /* 1 = public module member, 0 = private */
    char *module_name;  /* set when inside a module, NULL otherwise */
    char **type_params; /* T max<T>(T a, T b): the template's parameter names */
    int type_param_count;
    int is_lambda;      /* a lifted closure body: reads its captures from the closure record */
    char **cap_names;
    Type *cap_types;
    int cap_count;
    int is_extern;      /* `extern int f(...);`: defined in C */
    int is_variadic;    /* extern only: ends in `...` */
} FuncNode;

/* fn(int x) -> int { ... }. Typecheck lifts the body into `lifted` (a FuncNode
   appended to the program) and records what it captures; the value is a typed
   fn pointer. `heap` says whether the closure record must outlive the function. */
typedef struct {
    ASTNode base;
    ASTNode **params;
    int param_count;
    Type ret;
    ASTNode **body;
    int body_count;
    FuncNode *lifted;
    int heap;
} LambdaNode;

LambdaNode *make_lambda(ASTNode **params, int param_count, Type ret, ASTNode **body, int body_count);
/* visit n and every node under it (descending into lambda bodies) */
void ast_walk(ASTNode *n, void (*visit)(ASTNode *, void *), void *ud);

typedef struct {
    ASTNode base;
    ASTNode *condition;
    ASTNode **then_body;
    int then_count;
    ASTNode **else_body;
    int else_count;
} IfNode;

typedef struct {
    ASTNode base;
    ASTNode *condition;
    ASTNode **body;
    int body_count;
} WhileNode;

typedef struct {
    ASTNode base;
    ASTNode *init;
    ASTNode *condition;
    ASTNode *post;
    ASTNode **body;
    int body_count;
} ForNode;

typedef struct {
    ASTNode base;
    char *var_name;      /* loop variable name, e.g. "item" */
    int   use_ref;       /* 1 = auto&, 0 = auto (copy) */
    ASTNode *collection; /* the expression being iterated */
    ASTNode **body;
    int body_count;
} ForInNode;

typedef struct {
    ASTNode base;
    Type var_type;
    char *var_name;
    ASTNode *initializer;
} VarDeclNode;

typedef struct {
    ASTNode base;
    char *var_name;
    ASTNode *value;
} AssignNode;

typedef struct {
    ASTNode base;
    char *op;
    char *var_name;
    ASTNode *value;
    ASTNode *overload; /* `x = x op value` when the operator is overloaded (set by typecheck) */
} CompoundAssignNode;

typedef struct {
    ASTNode base;
    ASTNode *cond;
    ASTNode *then_expr;
    ASTNode *else_expr;
} TernaryNode;

typedef struct {
    ASTNode base;
    char *op;
    ASTNode *left;
    ASTNode *right;
    ASTNode *overload; /* call to Type_op_<name>(left, right) when the operator is overloaded (set by typecheck) */
} BinaryOpNode;

typedef struct {
    ASTNode base;
    char *op;
    ASTNode *operand;
    int postfix;
    int is_volatile; /* 1 if this deref is a volatile read */
    ASTNode *overload; /* call to Type_op_neg(operand) when unary minus is overloaded (set by typecheck) */
} UnaryOpNode;

typedef struct {
    ASTNode base;
    ASTNode *object;
    char *member;
} MemberAccessNode;

typedef struct {
    ASTNode base;
    ASTNode *object; /* NULL = this/implicit */
    char *member;
    ASTNode *value;
} MemberAssignNode;

typedef struct {
    ASTNode base;
    ASTNode *object;
    char *method;
    ASTNode **args;
    int arg_count;
    Type *type_args;   /* `obj.map<int>(f)` */
    int type_arg_count;
    Type *field_fn_type; /* `obj.f(args)` where f is a field holding a typed fn pointer (set by typecheck) */
    int is_ufcs; /* set by typecheck when `obj.method(args)` resolves to a free
                    function `method(obj, args)` rather than a real ClassName
                    method (UFCS sugar) — tells lower.c to emit a plain call
                    with the object prepended, instead of a ClassName_method
                    mangled call. */
} MethodCallNode;

typedef struct {
    ASTNode base;
    char *name;
    ASTNode **args;
    int arg_count;
    int is_indirect; /* `fp(args)` where fp is a variable holding a function address */
    int implicit_self; /* `helper(x)` inside a method that means `self.helper(x)` (set by typecheck) */
    Type *callee_type; /* typed fn pointer being called (is_fn), set by typecheck; NULL if untyped */
    Type *type_args;   /* explicit generic arguments: max<int>(a, b) */
    int type_arg_count;
} FuncCallNode;

typedef struct {
    ASTNode base;
    char *class_name;
    ASTNode **args;
    int arg_count;
    Type *type_args;   /* new Box<int>(...) */
    int type_arg_count;
} NewNode;

typedef struct {
    ASTNode base;
    char *name;
    int is_public;
    int is_packed; /* 1 = packed class (no alignment padding) */
    int is_union;  /* 1 = union class (all fields share offset 0, size = max field size) */
    FieldNode **fields;
    int field_count;
    MethodNode **methods;
    int method_count;
    ASTNode **ctor_params;
    int ctor_param_count;
    ASTNode **ctor_body;
    int ctor_body_count;
    int has_ctor;
    char **type_params;   /* class Box<T> { ... }: the template's parameter names */
    int type_param_count;
} ClassNode;

typedef struct {
    char *name;   /* variant identifier, e.g. "Red" */
    int   value;  /* integer value, e.g. 0 */
} EnumVariant;

typedef struct {
    ASTNode base;
    char *name;
    int is_public;
    EnumVariant *variants;
    int variant_count;
} EnumNode;

typedef struct {
    ASTNode base;
    ASTNode **declarations;
    int decl_count;
    char **includes;
    int include_count;
    char **cpp_includes;
    int cpp_include_count;
    char **links;       /* `extern link "name";` libraries */
    int link_count;
} ProgramNode;

typedef struct {
    ASTNode base;
    char *value;
    enum { LIT_INT, LIT_STRING, LIT_NIL, LIT_BOOL, LIT_FLOAT } lit_type;
} LiteralNode;

typedef struct { ASTNode base; char *name; char *bound; /* `T: Ord` in a type parameter list, else NULL */ } IdentifierNode;

/* (a, b): elements are checked against the expected or inferred tuple type,
   then `lowered` is the equivalent struct literal that lower.c emits. */
typedef struct {
    ASTNode base;
    ASTNode **elems;
    int elem_count;
    ASTNode *lowered;
} TupleNode;

/* try expr: `expr` yields (T, Error?) or Error?. On a non-nil error the
   enclosing function returns it; otherwise the value is T (or nothing). */
typedef struct {
    ASTNode base;
    ASTNode *operand;
    int mode;               /* set by typecheck: 1 = tuple operand, 2 = plain Error? */
    char *operand_class;    /* mode 1: the tuple class of the operand */
    int operand_count;      /* mode 1: its element count */
    char *result_class;     /* mode 1, 3+ elements: the tuple of all but the last */
    char *ret_class;        /* the enclosing function's tuple class, or NULL if it returns Error? */
    int ret_count;
} TryNode;

typedef struct {
    ASTNode base;
    ASTNode **items;
    int count;
} SpliceNode;

/* Created only during lowering: stands in for an expression whose value was
   already computed into IR temp `temp`. */
typedef struct { ASTNode base; int temp; } TempRefNode;

/* Each segment of an interpolated string: either a literal piece or an expr source */
typedef struct {
    int is_expr;   /* 0 = literal text, 1 = expression source */
    char *text;    /* literal text (no quotes) OR raw expression source */
} InterpSegment;

typedef struct {
    ASTNode base;
    InterpSegment *segments;
    int seg_count;
} InterpStringNode;

typedef struct { ASTNode base; char *header; } CppIncludeNode;
typedef struct { ASTNode base; ASTNode *value; } ReturnNode;

typedef struct { ASTNode base; } BreakNode;
typedef struct { ASTNode base; } ContinueNode;
typedef struct { ASTNode base; char *body; } AsmBlockNode;

typedef struct {
    ASTNode   base;
    ASTNode **body;
    int       body_count;
} UnsafeBlockNode;

typedef struct {
    ASTNode   base;
    ASTNode **body;
    int       body_count;
    char      flag[48];   /* hidden "this defer was reached" local, set by lower.c */
} DeferNode;

typedef struct {
    ASTNode base;
    Type var_type;
    char *var_name;
    ASTNode *initializer; /* may be NULL */
    int is_const;         /* 1 = const keyword was used */
    int array_size;       /* 0 = not a fixed array, >0 = fixed element count */
    char *section;        /* NULL = default (.data/.bss), else an @section("...")
                              name the linker should place this global under -
                              e.g. Limine boot-protocol request structs, which
                              must live in a section the bootloader scans for
                              before any of our code runs. */
} StaticVarNode;

/* initializers that cannot be laid out in .data and must run as code */
static inline int ast_needs_runtime_init(const ASTNode *e) {
    return e && (e->type == NODE_ARRAY_LITERAL || e->type == NODE_NEW || e->type == NODE_FUNC_CALL ||
                 e->type == NODE_METHOD_CALL || e->type == NODE_TERNARY || e->type == NODE_INTERP_STRING);
}

typedef struct {
    ASTNode base;
    char *name;              /* e.g. "Pmm" */
    FuncNode **funcs;        /* all functions (public and private) */
    int func_count;
    int *func_is_public;     /* parallel array: 1=public, 0=private */
    StaticVarNode **statics; /* static vars inside the module */
    int static_count;
} ModuleNode;

typedef struct {
    ASTNode base;
    ASTNode **elements;
    int elem_count;
} ArrayLiteralNode;

typedef struct {
    ASTNode base;
    ASTNode *object;
    ASTNode *index;
} IndexNode;

typedef struct {
    ASTNode base;
    ASTNode *object;
    ASTNode *index;
    ASTNode *value;
} IndexAssignNode;

ProgramNode *make_program();
EnumNode *make_enum(char *name, int is_public);
ClassNode *make_class(char *name, int is_public);
MethodNode *make_method(Type return_type, char *name);
FuncNode *make_func(Type return_type, char *name);
FieldNode *make_field(Type field_type, char *name, int is_public);
LiteralNode *make_literal(char *value, int lit_type);
IdentifierNode *make_identifier(char *name);
ReturnNode *make_return(ASTNode *value);
IfNode *make_if(ASTNode *condition);
WhileNode *make_while(ASTNode *condition);
ForNode *make_for(ASTNode *init, ASTNode *condition, ASTNode *post);
ForInNode *make_for_in(char *var_name, int use_ref, ASTNode *collection);
VarDeclNode *make_var_decl(Type type, char *name, ASTNode *init);
AssignNode *make_assign(char *name, ASTNode *value);
CompoundAssignNode *make_compound_assign(char *op, char *name, ASTNode *value);
TernaryNode *make_ternary(ASTNode *cond, ASTNode *then_expr, ASTNode *else_expr);
BinaryOpNode *make_binary_op(char *op, ASTNode *left, ASTNode *right);
UnaryOpNode *make_unary_op(char *op, ASTNode *operand, int postfix);
CppIncludeNode *make_cpp_include(char *header);
MemberAccessNode *make_member_access(ASTNode *obj, char *member);
MemberAssignNode *make_member_assign(ASTNode *obj, char *member, ASTNode *value);
MethodCallNode *make_method_call(ASTNode *obj, char *method);
FuncCallNode *make_func_call(char *name);
NewNode *make_new(char *class_name);
InterpStringNode *make_interp_string(const char *raw); /* raw = full string with quotes */
BreakNode *make_break();
ContinueNode *make_continue();
UnsafeBlockNode *make_unsafe_block(ASTNode **body, int body_count);
DeferNode *make_defer(ASTNode **body, int body_count);
TupleNode *make_tuple(ASTNode **elems, int count);
TryNode *make_try(ASTNode *operand);
SpliceNode *make_splice(ASTNode **items, int count);

typedef struct {
    ASTNode base;
    ASTNode *value;   /* NULL for default arm */
    int is_default;
    ASTNode **body;
    int body_count;
} SwitchCaseNode;

typedef struct {
    ASTNode base;
    ASTNode *subject;          /* the expression being switched on */
    SwitchCaseNode **cases;    /* array of case arms (includes default if present) */
    int case_count;
} SwitchNode;

SwitchCaseNode *make_switch_case(ASTNode *value, int is_default);
SwitchNode *make_switch(ASTNode *subject);
ArrayLiteralNode *make_array_literal(ASTNode **elems, int count);
IndexNode *make_index(ASTNode *object, ASTNode *index);
IndexAssignNode *make_index_assign(ASTNode *object, ASTNode *index, ASTNode *value);
Type make_simple_type(char *name, int nullable);
Type make_array_type(Type elem, int fixed_size);
Type make_multi_type(Type *elems, int count, int is_any, int fixed_size);
Type make_ref_type(Type inner);
Type make_fn_type(Type *params, int count, Type ret);
Type make_rawptr_type(Type inner);
ModuleNode *make_module(char *name);

typedef struct {
    ASTNode   base;
    char     *class_name;
    Type     *type_args;     /* Box<int> { ... } */
    int       type_arg_count;
    char    **field_names;   /* parallel arrays */
    ASTNode **field_values;
    int       field_count;
} StructLiteralNode;

/* ── struct layout ────────────────────────────────────────────────────────────
 *
 * ONE definition of how a class is laid out in memory, shared by every pass
 * that needs it. It used to be duplicated (lower.c had its own copy) and any
 * pass that computed an offset slightly differently from another would read or
 * write the wrong bytes — silently, since nothing checks.
 *
 * Rules, matching what the codegen has always assumed:
 *   - int8/uint8 = 1 byte, int16/uint16 = 2, int32/uint32/float32 = 4,
 *     everything else (int, int64, usize, ptr, str, float, class refs) = 8.
 *   - a fixed-size array field occupies elem_size * count bytes.
 *   - a field whose type is itself a class occupies that class's full size.
 *   - union classes put every field at offset 0 and take the widest field,
 *     rounded up to 8.
 *   - non-packed structs round their total size up to a multiple of 16.
 */

/* Byte width of one field, including fixed-size arrays and nested classes. */
int ast_field_byte_width(ClassNode **classes, int class_count, FieldNode *f);

/* Total byte size of a class, or 8 if it isn't found. */
int ast_class_byte_size(ClassNode **classes, int class_count, const char *name);

/* Byte offset of `field` within `cls`, or -1 if either is unknown.
 * out_width receives the field's own width (so callers can emit a correctly
 * sized load/store), and out_type_name its declared type name. Either may be
 * NULL if not wanted. */
int ast_field_offset(ClassNode **classes, int class_count,
                     const char *cls, const char *field,
                     int *out_width, const char **out_type_name);

/* Is `name` a known class? Distinguishes "a struct laid out inline" from a
   plain scalar, which callers need before treating a size as a slot count. */
int ast_is_class(ClassNode **classes, int class_count, const char *name);

/* A by-value aggregate: a declared class with fields and no constructor, whose
   bytes live inline. Distinguishes `struct Point { int x; int y; }` from both
   `class Foo { Foo() {...} }` (heap, made with `new`) and an interface-only
   declaration like `class Error { fn message() -> str }` (an opaque handle
   whose values are pointers). Callers use this to decide address-vs-load. */
/* stamp position/flags on a node the parser allocates itself */
void ast_stamp(ASTNode *n);
int ast_sysv_aggregate(ClassNode **classes, int class_count, const char *name);

/* A scalar of a by-value struct, at its offset in Hylian's layout and in C's.
   Lets the call lowering marshal structs whose layouts differ (nested structs,
   fixed arrays, unions, fields C would pad). */
typedef struct { int h_off, c_off, size, is_float; } CLeaf;
/* Flatten `name` into C-layout leaves (at most `max`); returns the leaf count, or
   0 if it can't be done. *csize is the struct's size in C, *desc the same
   descriptor ast_sysv_aggregate returns. A union is treated as integer bytes. */
int ast_c_layout(ClassNode **classes, int class_count, const char *name,
                 CLeaf *out, int max, int *csize, int *desc);
int ast_is_value_aggregate(ClassNode **classes, int class_count, const char *name);

/* Does `name` declare a constructor? `new` needs this to know whether to
   emit a call to <name>__ctor after allocating. */
int ast_class_has_ctor(ClassNode **classes, int class_count, const char *name);
#endif
