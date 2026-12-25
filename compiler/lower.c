#include "lower.h"
#include "ir.h"
#include "ast.h"
#include "typecheck.h"
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

static char *module_names[64];
static int   module_count = 0;

static int lower_is_module(const char *name) {
    for (int i = 0; i < module_count; i++)
        if (strcmp(module_names[i], name) == 0) return 1;
    return 0;
}



#define MAX_LOOP_DEPTH 32
#define MAX_STATIC_LOWER 256
#define MAX_LOCAL_STATIC_ALIASES 64

typedef struct {
    int break_lbl;
    int cont_lbl;
} LoopEntry;

typedef struct {
    const char *name;
    const char *type_name;
    int         is_aggregate;
} LowerStaticVar;

/* Maps an original local-static name to its mangled .data label */
typedef struct {
    const char *orig_name;    /* as written in source, e.g. "buf"            */
    const char *mangled_name; /* unique .data label, e.g. "__static_3__buf"  */
    int         array_size;   /* 0 = scalar, >0 = fixed array                */
} LocalStaticAlias;

typedef struct {
    IRModule  *mod;
    int        next_temp;    /* monotonically increasing temp ID (per-function) */
    int        next_label;   /* monotonically increasing label ID (global)      */
    LoopEntry  loop_stack[MAX_LOOP_DEPTH];
    int        loop_top;
    LowerStaticVar static_vars[MAX_STATIC_LOWER];
    int        static_var_count;
    /* Function-local static variable name → mangled .data label */
    LocalStaticAlias local_static_aliases[MAX_LOCAL_STATIC_ALIASES];
    int              local_static_alias_count;
    /* Top-level / module-level static arrays (flat layout, no heap header) */
    const char *top_static_array_names[MAX_STATIC_LOWER];
    const char *top_static_array_types[MAX_STATIC_LOWER];
    int         top_static_array_count;
    /* Current class context (non-NULL inside method / ctor) */
    const char *class_name;
    /* Current module context (non-NULL inside a module function) */
    const char *current_module;
    /* Sibling function names in the current module (for intra-module call mangling) */
    const char *module_func_names[64];
    int         module_func_count;
    /* Arena / unsafe tracking */
    int         in_unsafe;          /* 1 when inside an unsafe { } block    */
    int         has_arena;          /* 1 when current function owns an arena */
    ASTNode   **cur_body;           /* body of the function being lowered (closure escape check) */
    int         cur_body_count;
    const char *pending_sret;       /* struct type the NEXT lower_func_body returns by value */
    const char *fn_sret;            /* ...and the one being lowered now (hidden __sret param) */
    const Type *pending_ret;        /* declared return type of the NEXT lower_func_body */
    const Type *fn_ret;             /* ...and of the one being lowered now */
    int         arena_used;         /* 1 once the function emits an arena allocation */
    int        *arena_glue;         /* indices of the arena_init/arena_free instrs */
    int         arena_glue_count;
    int         arena_glue_cap;
    /* Names ALLOCA'd in the function currently being lowered (params and
       locals). A bare identifier inside a method resolves to a field of the
       enclosing class only if no local of that name shadows it. */
    const char *local_names[256];
    int         local_name_count;
    /* Parameters whose type is a by-value struct. They arrive as a POINTER to
       the caller's copy, so a field access on them must load that pointer,
       not take the address of the slot holding it. */
    const char *struct_param_names[32];
    int         struct_param_count;
    /* `defer` statements found in the function being lowered (see
       collect_defers), and whether their bodies are being emitted right now
       (so a `return` inside a deferred block doesn't re-run them) */
    DeferNode  *defers[32];
    int         defer_count;
    int         defer_emitting;
} LowerState;


static int alloc_temp(LowerState *s)  { return s->next_temp++; }
static int alloc_label(LowerState *s) { return s->next_label++; }

static int lower_has_class(LowerState *s, const char *type_name) {
    if (!s || !s->mod || !type_name) return 0;
    for (int i = 0; i < s->mod->class_count; i++) {
        ClassNode *cls = s->mod->classes[i];
        if (cls && cls->name && strcmp(cls->name, type_name) == 0)
            return 1;
    }
    return 0;
}

static void lower_register_static_var(LowerState *s, const char *name, const char *type_name) {
    if (!s || !name || s->static_var_count >= MAX_STATIC_LOWER) return;
    LowerStaticVar *sv = &s->static_vars[s->static_var_count++];
    sv->name = name;
    sv->type_name = type_name;
    sv->is_aggregate = lower_has_class(s, type_name);
}

static const char *lower_static_aggregate_type(LowerState *s, const char *name) {
    if (!s || !name) return NULL;
    for (int i = 0; i < s->static_var_count; i++) {
        LowerStaticVar *sv = &s->static_vars[i];
        if (sv->is_aggregate && sv->name && strcmp(sv->name, name) == 0)
            return sv->type_name;
    }
    return NULL;
}

/*
 * Look up a function-local static alias.  Returns the mangled .data label
 * for `name` if one was registered with lower_stmt / NODE_STATIC_VAR,
 * or NULL if the name is not a local static in the current function.
 */
static const LocalStaticAlias *lower_find_local_static(const LowerState *s, const char *name) {
    if (!s || !name) return NULL;
    for (int i = 0; i < s->local_static_alias_count; i++) {
        const LocalStaticAlias *a = &s->local_static_aliases[i];
        if (a->orig_name && strcmp(a->orig_name, name) == 0)
            return a;
    }
    return NULL;
}

/*
 * Return the element type name for a top-level or module-level static array,
 * or NULL if `name` is not in that table.
 */
static const char *lower_find_top_static_array_type(const LowerState *s, const char *name) {
    if (!s || !name) return NULL;
    for (int i = 0; i < s->top_static_array_count; i++) {
        if (s->top_static_array_names[i] &&
            strcmp(s->top_static_array_names[i], name) == 0)
            return s->top_static_array_types[i];
    }
    return NULL;
}



static void loop_push(LowerState *s, int brk, int cont) {
    if (s->loop_top < MAX_LOOP_DEPTH) {
        s->loop_stack[s->loop_top].break_lbl = brk;
        s->loop_stack[s->loop_top].cont_lbl  = cont;
        s->loop_top++;
    }
}
static void loop_pop(LowerState *s) { if (s->loop_top > 0) s->loop_top--; }
static int  loop_break(LowerState *s) { return s->loop_top > 0 ? s->loop_stack[s->loop_top-1].break_lbl : -1; }
static int  loop_cont(LowerState *s)  { return s->loop_top > 0 ? s->loop_stack[s->loop_top-1].cont_lbl  : -1; }

/* Helper: emit a ALLOCA + optional STORE_VAR 0 for a local variable */
static void emit_alloca(LowerState *s, const char *name, const char *type_name, int type_kind) {
    /* Record the name so lower_is_self_field() can let locals shadow fields. */
    if (name && s->local_name_count < 256)
        s->local_names[s->local_name_count++] = name;
    IRInstr *a      = ir_emit(s->mod, IR_ALLOCA);
    a->str_extra    = strdup(name);
    a->str_extra2   = type_name ? strdup(type_name) : NULL;
    a->extra_int    = type_kind;
}

/* Helper: classify argument type for print/println dispatch */
static int classify_print_arg(ASTNode *arg) {
    if (!arg) return PRINT_ARG_INT;
    if (arg->type == NODE_INTERP_STRING) return PRINT_ARG_INTERP;
    if (arg->type == NODE_LITERAL && ((LiteralNode *)arg)->lit_type == LIT_STRING)
        return PRINT_ARG_STR_LIT;
    if (arg->type == NODE_LITERAL && ((LiteralNode *)arg)->lit_type == LIT_FLOAT)
        return PRINT_ARG_FLOAT;
    /* Check resolved type for float */
    if (arg->resolved_type.kind == TYPE_SIMPLE && arg->resolved_type.name &&
        (strcmp(arg->resolved_type.name, "float") == 0 ||
         strcmp(arg->resolved_type.name, "double") == 0 ||
         strcmp(arg->resolved_type.name, "float64") == 0 ||
         strcmp(arg->resolved_type.name, "float32") == 0))
        return PRINT_ARG_FLOAT;
    /* Check resolved type for str pointer */
    if (arg->resolved_type.kind == TYPE_SIMPLE && arg->resolved_type.name &&
        strcmp(arg->resolved_type.name, "str") == 0)
        return PRINT_ARG_STR_PTR;
    /* Method call returning str (e.g. .message()) */
    if (arg->type == NODE_METHOD_CALL &&
        strcmp(((MethodCallNode *)arg)->method, "message") == 0)
        return PRINT_ARG_STR_PTR;
    return PRINT_ARG_INT;
}


static int  lower_is_self_field(LowerState *s, const char *name);
static int  lower_fixed_field(ASTNode *obj, LowerState *s, const char **elem);
static int  lower_ptr_plus(LowerState *s, int base, int off);
static int  lower_object_base_ptr(ASTNode *obj, LowerState *s);
static int  lower_is_value_struct(LowerState *s, const Type *t);
static void lower_emit_memcpy(LowerState *s, int tdst, int tsrc, int size);
static int lower_stored_value(ASTNode *e, LowerState *s);
static int  lower_is_struct_param(LowerState *s, const char *name);
static int  lower_expr(ASTNode *node, LowerState *s);
static void lower_stmt(ASTNode *node, LowerState *s);
static void lower_stmts(ASTNode **stmts, int count, LowerState *s);

/*
 * Compute the byte width of a struct field, mirroring codegen_asm.c's
 * field_total_byte_width(). Handles primitives, nested class types, and
 * fixed-size array fields (e.g. uint8[56] = 56 bytes). Crucially, this must
 * agree with the codegen — otherwise nested struct field chains compute
 * the wrong cumulative offset and end up reading garbage memory.
 */
static int lower_field_byte_width(LowerState *s, FieldNode *f) {
    return ast_field_byte_width(s->mod->classes, s->mod->class_count, f);
}


/*
 * Walk a chain of NODE_MEMBER_ACCESS nodes on a stack struct (no-ctor class)
 * and return a temp whose value is the base address of the innermost struct
 * object (the named variable). Also accumulates the byte offset of all the
 * intermediate fields into *out_byte_offset so the caller can emit a single
 * IR_GET_FIELD at (base + out_byte_offset) + final_field_offset.
 *
 * Returns -1 if the chain is not a plain stack-struct access (in which case
 * the caller should fall back to lower_expr for the object).
 *
 * out_type_name is set to the type of the object at the point where the
 * chain bottoms out (i.e. the type whose field we'll finally read).
 */
static int lower_is_struct_param(LowerState *s, const char *name);
static int lower_stack_struct_addrof(ASTNode *node, LowerState *s,
                                     int *out_byte_offset,
                                     const char **out_type_name) {
    if (!node) return -1;

    if (node->type == NODE_IDENTIFIER) {
        /* Bottom of the chain — must be a known stack struct variable */
        if (node->resolved_type.kind != TYPE_SIMPLE || !node->resolved_type.name)
            return -1;
        /* Check it is a no-ctor (stack) class */
        int is_stack = 0;
        if (s->mod) {
            for (int i = 0; i < s->mod->class_count; i++) {
                ClassNode *cn = s->mod->classes[i];
                if (cn && cn->name &&
                    strcmp(cn->name, node->resolved_type.name) == 0) {
                    is_stack = !cn->has_ctor;
                    break;
                }
            }
        }
        if (!is_stack) return -1;
        /* Emit IR_ADDROF for the named variable - or, for a by-value struct
           PARAMETER, which holds a pointer to the caller's copy, load that pointer */
        const char *vname = ((IdentifierNode *)node)->name;
        int t = alloc_temp(s);
        IRInstr *av   = ir_emit(s->mod, lower_is_struct_param(s, vname) ? IR_LOAD_VAR : IR_ADDROF);
        av->dest      = irop_temp(t);
        av->str_extra = strdup(vname);
        *out_byte_offset = 0;
        *out_type_name   = node->resolved_type.name;
        return t;
    }

    if (node->type == NODE_MEMBER_ACCESS) {
        MemberAccessNode *ma = (MemberAccessNode *)node;
        if (!ma->object || ma->object->resolved_type.kind != TYPE_SIMPLE ||
            !ma->object->resolved_type.name)
            return -1;
        /* Recurse into the inner object */
        int inner_offset = 0;
        const char *inner_type = NULL;
        int tbase = lower_stack_struct_addrof(ma->object, s, &inner_offset, &inner_type);
        if (tbase < 0) return -1;
        /* Find the byte offset of ma->member within inner_type.
         * We look it up from the class registry on the AST side (ClassNode fields). */
        if (!inner_type || !s->mod) return -1;
        ClassNode *cls = NULL;
        for (int i = 0; i < s->mod->class_count; i++) {
            if (s->mod->classes[i] && s->mod->classes[i]->name &&
                strcmp(s->mod->classes[i]->name, inner_type) == 0) {
                cls = s->mod->classes[i];
                break;
            }
        }
        if (!cls) return -1;
        const char *ftype = NULL;
        int foff = ast_field_offset(s->mod->classes, s->mod->class_count,
                                    inner_type, ma->member, NULL, &ftype);
        if (foff < 0) return -1;
        *out_byte_offset = inner_offset + foff;
        *out_type_name   = ftype; /* type of the field we just stepped through */
        return tbase;
    }

    return -1; /* not a simple chain */
}



/*
 * Return a temp holding the BASE ADDRESS of the object `obj` refers to, for a
 * field read or write. This is the one place that decision is made, because
 * getting it wrong in only one of the two paths is exactly the bug that made
 * `self.n = x` write through the wrong pointer while `return self.n` read
 * through the right one.
 *
 * The cases that differ:
 *   - obj == NULL, or the identifier `self`: `self` is ALWAYS a pointer to the
 *     object (it arrives in rdi), so its base address is the value stored in
 *     the slot — a load, never an addrof. Taking the address of the slot yields
 *     a pointer to the pointer, and every field access through it lands in the
 *     caller's frame instead of the object.
 *   - a heap object (class with a constructor, made with `new`): the local
 *     holds the pointer, so again a load.
 *   - a bare stack struct: the local IS the struct data, so its address is what
 *     is wanted — an addrof.
 *   - a chained access like `ev.key.keysym`: walk the chain accumulating byte
 *     offsets rather than dereferencing each intermediate field as a pointer.
 */
static int lower_object_base_ptr(ASTNode *obj, LowerState *s) {
    /* implicit self (`n = 1` inside a method) */
    if (!obj) {
        int t = alloc_temp(s);
        IRInstr *lv   = ir_emit(s->mod, IR_LOAD_VAR);
        lv->dest      = irop_temp(t);
        lv->str_extra = strdup("self");
        return t;
    }

    if (obj->type == NODE_IDENTIFIER) {
        const char *vname = ((IdentifierNode *)obj)->name;

        /* explicit `self.field` — same pointer-valued local as above */
        if (strcmp(vname, "self") == 0) {
            int t = alloc_temp(s);
            IRInstr *lv   = ir_emit(s->mod, IR_LOAD_VAR);
            lv->dest      = irop_temp(t);
            lv->str_extra = strdup("self");
            return t;
        }

        /* A bare field name used as an OBJECT, e.g. `b.x` inside a method where
           `b` is a nested struct field. The base address is self + offset(b).
           Without this, `b` resolved as a global variable named b and failed to
           link — the implicit receiver worked for `b` alone but not for `b.x`. */
        if (lower_is_self_field(s, vname)) {
            int width = 0;
            const char *ftype = NULL;
            int off = ast_field_offset(s->mod->classes, s->mod->class_count,
                                       s->class_name, vname, &width, &ftype);
            int tself = alloc_temp(s);
            IRInstr *lv   = ir_emit(s->mod, IR_LOAD_VAR);
            lv->dest      = irop_temp(tself);
            lv->str_extra = strdup("self");
            if (off <= 0) return tself;
            int tadj = alloc_temp(s);
            IRInstr *add = ir_emit(s->mod, IR_ADD);
            add->dest = irop_temp(tadj);
            add->src1 = irop_temp(tself);
            add->src2 = irop_const_int((long)off);
            return tadj;
        }

        /* A by-value struct PARAMETER holds a pointer to the caller's copy. */
        if (lower_is_struct_param(s, vname)) {
            int t = alloc_temp(s);
            IRInstr *lv   = ir_emit(s->mod, IR_LOAD_VAR);
            lv->dest      = irop_temp(t);
            lv->str_extra = strdup(vname);
            return t;
        }

        /* ADDROF is correct ONLY for a by-value aggregate, where the local IS
           the data. For anything else — a heap class made with `new`, or a
           non-class type like Error/str/ptr — the local holds a pointer (or the
           value itself) and must be LOADED.
           Defaulting to ADDROF for unknown types is what briefly broke
           `e.message()` on an Error: Error isn't a declared class, so it took
           the by-value path and passed the address of the slot holding the
           pointer instead of the pointer. */
        int use_addrof = 0;
        if (obj->resolved_type.kind == TYPE_SIMPLE && obj->resolved_type.name) {
            const char *tn = obj->resolved_type.name;
            use_addrof = ast_is_value_aggregate(s->mod->classes, s->mod->class_count, tn);
        }

        int t = alloc_temp(s);
        IRInstr *ins  = ir_emit(s->mod, use_addrof ? IR_ADDROF : IR_LOAD_VAR);
        ins->dest      = irop_temp(t);
        ins->str_extra = strdup(vname);
        return t;
    }

    if (obj->type == NODE_MEMBER_ACCESS) {
        int cum_offset = 0;
        const char *chain_type = NULL;
        int tbase = lower_stack_struct_addrof(obj, s, &cum_offset, &chain_type);
        if (tbase >= 0 && cum_offset > 0) {
            int tadj = alloc_temp(s);
            IRInstr *add = ir_emit(s->mod, IR_ADD);
            add->dest = irop_temp(tadj);
            add->src1 = irop_temp(tbase);
            add->src2 = irop_const_int((long)cum_offset);
            return tadj;
        }
        if (tbase >= 0) return tbase;
    }

    return lower_expr(obj, s);
}


/* Is `name` a field of the class we're currently lowering a method of?
   Inside a method, a bare `x` means `self.x` if the class has a field called
   x — that's the whole point of the implicit receiver. Without this check the
   identifier fell through to an ordinary variable load, which resolved to a
   GLOBAL symbol named `x` and failed at link time with "undefined reference to
   x". Writes through the implicit receiver already worked (NODE_MEMBER_ASSIGN
   handles a NULL object), so only reads were broken — meaning `x = v;` in a
   constructor compiled while `return x;` in a method did not. */
/* A `T name[N];` field lives inline in its object. If `obj` is one, emit its
   address and name the element type; otherwise -1. */
static int lower_fixed_field(ASTNode *obj, LowerState *s, const char **elem) {
    if (!obj) return -1;
    const Type *t = &obj->resolved_type;
    if (t->kind != TYPE_ARRAY || t->fixed_size <= 0 || t->elem_type_count < 1) return -1;
    ASTNode *base = NULL;
    const char *cls = NULL, *field = NULL;
    if (obj->type == NODE_MEMBER_ACCESS) {
        MemberAccessNode *ma = (MemberAccessNode *)obj;
        if (!ma->object || ma->object->resolved_type.kind != TYPE_SIMPLE) return -1;
        base = ma->object; cls = ma->object->resolved_type.name; field = ma->member;
    } else if (obj->type == NODE_IDENTIFIER && lower_is_self_field(s, ((IdentifierNode *)obj)->name)) {
        cls = s->class_name; field = ((IdentifierNode *)obj)->name;
    } else return -1;
    int width = 0; const char *ftype = NULL;
    int off = cls ? ast_field_offset(s->mod->classes, s->mod->class_count, cls, field, &width, &ftype) : -1;
    if (off < 0) return -1;
    if (elem) *elem = t->elem_types[0].name;
    int tb = lower_object_base_ptr(base, s);
    return off > 0 ? lower_ptr_plus(s, tb, off) : tb;
}

static int lower_is_self_field(LowerState *s, const char *name) {
    if (!s || !s->class_name || !name || !s->mod) return 0;
    /* A local or parameter of the same name shadows the field. */
    for (int i = 0; i < s->local_name_count; i++)
        if (s->local_names[i] && strcmp(s->local_names[i], name) == 0) return 0;
    int width = 0;
    const char *tname = NULL;
    return ast_field_offset(s->mod->classes, s->mod->class_count,
                            s->class_name, name, &width, &tname) >= 0;
}

/* Emit a store of temp `tval` into the implicit-receiver field `name`. */
static void lower_store_self_field(LowerState *s, const char *name, int tval) {
    int tself = alloc_temp(s);
    IRInstr *lv   = ir_emit(s->mod, IR_LOAD_VAR);
    lv->dest      = irop_temp(tself);
    lv->str_extra = strdup("self");

    IRInstr *sf    = ir_emit(s->mod, IR_SET_FIELD);
    sf->src1       = irop_temp(tself);
    sf->src2       = irop_temp(tval);
    sf->str_extra  = strdup(s->class_name);
    sf->str_extra2 = strdup(name);
}

/* Emit a load of the implicit-receiver field `name`; returns its temp. */
static int lower_load_self_field(LowerState *s, const char *name) {
    int tself = alloc_temp(s);
    IRInstr *lv   = ir_emit(s->mod, IR_LOAD_VAR);
    lv->dest      = irop_temp(tself);
    lv->str_extra = strdup("self");

    int tf = alloc_temp(s);
    IRInstr *gf    = ir_emit(s->mod, IR_GET_FIELD);
    gf->dest       = irop_temp(tf);
    gf->src1       = irop_temp(tself);
    gf->str_extra  = strdup(s->class_name);
    gf->str_extra2 = strdup(name);
    return tf;
}


/* A by-value aggregate: a class/struct with no constructor. These live inline
   (in a stack slot or inside another aggregate) rather than behind a pointer,
   which is what makes them different from `class` for argument passing. */
static int lower_is_value_struct(LowerState *s, const Type *t) {
    if (!s || !s->mod || !t) return 0;
    if (t->kind != TYPE_SIMPLE || !t->name) return 0;
    return ast_is_value_aggregate(s->mod->classes, s->mod->class_count, t->name);
}

static int lower_is_struct_param(LowerState *s, const char *name) {
    if (!s || !name) return 0;
    for (int i = 0; i < s->struct_param_count; i++)
        if (s->struct_param_names[i] && strcmp(s->struct_param_names[i], name) == 0)
            return 1;
    return 0;
}

static ClassNode *lower_find_class(LowerState *s, const char *name) {
    if (!s || !s->mod || !name) return NULL;
    for (int i = 0; i < s->mod->class_count; i++) {
        ClassNode *cn = s->mod->classes[i];
        if (cn && cn->name && strcmp(cn->name, name) == 0)
            return cn;
    }
    return NULL;
}

static int lower_class_payload_size(LowerState *s, const char *name) {
    return ast_class_byte_size(s->mod->classes, s->mod->class_count, name);
}

static const char *lower_int_load_type_for_size(int size) {
    switch (size) {
    case 1: return "uint8";
    case 2: return "uint16";
    case 4: return "uint32";
    case 8: return "uint64";
    default: return NULL;
    }
}

/*
 * Lower one call argument. A by-value struct is COPIED into a hidden local and
 * its address passed, which is what gives struct arguments value semantics:
 * the callee can mutate its parameter freely without the caller seeing it.
 *
 * Passing the struct through lower_expr() instead (the old behaviour) loaded
 * only its first 8 bytes and handed that over as if it were the whole thing,
 * so `p.dot(q)` read q.x as the entire struct and computed nonsense.
 */
static int lower_call_arg(ASTNode *arg, LowerState *s) {
    if (!arg || !lower_is_value_struct(s, &arg->resolved_type))
        return lower_expr(arg, s);

    const char *tname = arg->resolved_type.name;
    int size = ast_class_byte_size(s->mod->classes, s->mod->class_count, tname);

    int uid = alloc_label(s);
    char copy_name[64];
    snprintf(copy_name, sizeof(copy_name), "__argcopy_%d", uid);
    emit_alloca(s, copy_name, tname, TYPE_SIMPLE);

    int tsrc = lower_object_base_ptr(arg, s);

    int tdst = alloc_temp(s);
    IRInstr *af   = ir_emit(s->mod, IR_ADDROF);
    af->dest      = irop_temp(tdst);
    af->str_extra = strdup(copy_name);

    int tcount = alloc_temp(s);
    IRInstr *cn = ir_emit(s->mod, IR_CONST_INT);
    cn->dest = irop_temp(tcount);
    cn->src1 = irop_const_int(size);

    IRInstr *cp    = ir_emit(s->mod, IR_MEMCPY);
    cp->dest       = irop_temp(alloc_temp(s));
    cp->src1       = irop_temp(tdst);
    cp->src2       = irop_temp(tsrc);
    cp->extra_src  = irop_temp(tcount);

    return tdst;
}

/* If the instruction just emitted is a C call returning a struct by value
   (its value is the ADDRESS of a hidden buffer), copy that buffer into the
   struct variable `var` and return 1. */
static int lower_copy_struct_return(LowerState *s, const char *var, int taddr) {
    if (s->mod->instr_count == 0) return 0;
    IRInstr *last = &s->mod->instrs[s->mod->instr_count - 1];
    if (last->op != IR_CALL || !last->ret_aggr || last->dest.temp_id != taddr) return 0;
    int size = last->ret_aggr >> 2;
    int tdst = alloc_temp(s);
    IRInstr *af = ir_emit(s->mod, IR_ADDROF);
    af->dest = irop_temp(tdst);
    af->str_extra = strdup(var);
    int tcount = alloc_temp(s);
    IRInstr *cn = ir_emit(s->mod, IR_CONST_INT);
    cn->dest = irop_temp(tcount);
    cn->src1 = irop_const_int(size);
    IRInstr *cp   = ir_emit(s->mod, IR_MEMCPY);
    cp->dest      = irop_temp(alloc_temp(s));
    cp->src1      = irop_temp(tdst);
    cp->src2      = irop_temp(taddr);
    cp->extra_src = irop_temp(tcount);
    return 1;
}

/* A struct that C would lay out differently from Hylian (nested struct, array,
   union, padding): copy it leaf by leaf into a buffer shaped like C's, or the
   other way. `to_c` picks the direction; `buf` is the C-layout buffer's
   address and `hy` the Hylian one. Neighbouring leaves that line up in both
   layouts are copied together. */
static int lower_ptr_plus(LowerState *s, int base, int off) {
    if (!off) return base;
    int tc = alloc_temp(s), t = alloc_temp(s);
    IRInstr *c = ir_emit(s->mod, IR_CONST_INT);
    c->dest = irop_temp(tc); c->src1 = irop_const_int(off);
    IRInstr *a = ir_emit(s->mod, IR_ADD);
    a->dest = irop_temp(t); a->src1 = irop_temp(base); a->src2 = irop_temp(tc);
    return t;
}

static void lower_marshal(LowerState *s, int hy, int buf, const CLeaf *lv, int n, int to_c) {
    for (int i = 0; i < n; ) {
        int j = i, len = lv[i].size;
        while (j + 1 < n && lv[j + 1].h_off == lv[j].h_off + lv[j].size &&
               lv[j + 1].c_off == lv[j].c_off + lv[j].size) { j++; len += lv[j].size; }
        int from = to_c ? hy : buf, to = to_c ? buf : hy;
        int foff = to_c ? lv[i].h_off : lv[i].c_off, toff = to_c ? lv[i].c_off : lv[i].h_off;
        int tf = lower_ptr_plus(s, from, foff), tt = lower_ptr_plus(s, to, toff);
        lower_emit_memcpy(s, tt, tf, len);
        i = j + 1;
    }
}

/* a local the size of a C struct: a packed class of 8-byte words, made on demand */
static const char *lower_image_class(LowerState *s, int csize) {
    char nm[48];
    snprintf(nm, sizeof nm, "__cimg_%d", csize);
    if (!ast_is_class(s->mod->classes, s->mod->class_count, nm)) {
        ClassNode *cn = make_class(strdup(nm), 1);
        cn->is_packed = 1;
        cn->fields = malloc(((csize + 7) / 8) * sizeof(FieldNode *));
        for (int i = 0; i < (csize + 7) / 8; i++) {
            char fn[16];
            snprintf(fn, sizeof fn, "w%d", i);
            cn->fields[cn->field_count++] = make_field(make_simple_type("int", 0), strdup(fn), 1);
        }
        s->mod->classes = realloc(s->mod->classes, (s->mod->class_count + 1) * sizeof(ClassNode *));
        s->mod->classes[s->mod->class_count++] = cn;
    }
    for (int i = 0; i < s->mod->class_count; i++)
        if (!strcmp(s->mod->classes[i]->name, nm)) return s->mod->classes[i]->name;
    return NULL;
}

/* "float" / "float32" when `t` is a float type (array elements are stored as raw
   words, so reading one back has to reinterpret the bits), else NULL. */
static const char *lower_float_type_name(const Type *t) {
    if (!t || t->kind != TYPE_SIMPLE || !t->name) return NULL;
    if (!strcmp(t->name, "float") || !strcmp(t->name, "double") || !strcmp(t->name, "float64")) return "float";
    if (!strcmp(t->name, "float32")) return "float32";
    return NULL;
}
static const char *lower_array_elem_float(const Type *arr) {
    if (!arr || arr->kind != TYPE_ARRAY || arr->elem_type_count < 1) return NULL;
    return lower_float_type_name(&arr->elem_types[0]);
}

/* Address of the struct that expression `e` evaluates to. A call returning a
   struct, and `new`, already produce an address; a variable / field chain is
   resolved with lower_object_base_ptr. */
static int lower_struct_value_addr(ASTNode *e, LowerState *s) {
    if (e->type == NODE_FUNC_CALL || e->type == NODE_NEW || e->type == NODE_METHOD_CALL ||
        e->type == NODE_STRUCT_LITERAL)
        return lower_expr(e, s);
    return lower_object_base_ptr(e, s);
}

/* memcpy `size` bytes from the address in temp `tsrc` to the address in temp `tdst` */
/* A value about to be kept in an array. Arrays hold one word per element, so a
   struct is stored as a pointer to its own heap copy: the array never points
   into a stack frame, and later changes to the source don't show through. */
static int lower_call_named(LowerState *s, const char *fn, int *args, int nargs);
static int lower_stored_value(ASTNode *e, LowerState *s) {
    if (!lower_is_value_struct(s, &e->resolved_type)) return lower_expr(e, s);
    int size = ast_class_byte_size(s->mod->classes, s->mod->class_count, e->resolved_type.name);
    int tsrc = lower_struct_value_addr(e, s);
    int tsize = alloc_temp(s);
    IRInstr *c = ir_emit(s->mod, IR_CONST_INT);
    c->dest = irop_temp(tsize);
    c->src1 = irop_const_int(size);
    int tbox = lower_call_named(s, "hylian_closure_alloc", &tsize, 1);
    lower_emit_memcpy(s, tbox, tsrc, size);
    return tbox;
}

static void lower_emit_memcpy(LowerState *s, int tdst, int tsrc, int size) {
    int tcount = alloc_temp(s);
    IRInstr *cn = ir_emit(s->mod, IR_CONST_INT);
    cn->dest = irop_temp(tcount);
    cn->src1 = irop_const_int(size);
    IRInstr *cp   = ir_emit(s->mod, IR_MEMCPY);
    cp->dest      = irop_temp(alloc_temp(s));
    cp->src1      = irop_temp(tdst);
    cp->src2      = irop_temp(tsrc);
    cp->extra_src = irop_temp(tcount);
}

/* `T var = expr;` / `var = expr;` for a by-value struct: copy ALL of it. (It used
   to move a single 8-byte word - the first field - and drop the rest.) */
static void lower_struct_assign_var(LowerState *s, const char *var, ASTNode *e) {
    int size = ast_class_byte_size(s->mod->classes, s->mod->class_count, e->resolved_type.name);
    int tsrc = lower_struct_value_addr(e, s);
    int tdst = alloc_temp(s);
    IRInstr *af = ir_emit(s->mod, IR_ADDROF);
    af->dest = irop_temp(tdst);
    af->str_extra = strdup(var);
    lower_emit_memcpy(s, tdst, tsrc, size);
}

static int lower_c_call_arg(ASTNode *arg, LowerState *s) {
    if (!arg || !lower_is_value_struct(s, &arg->resolved_type))
        return lower_expr(arg, s);

    const char *load_type = lower_int_load_type_for_size(
        lower_class_payload_size(s, arg->resolved_type.name));
    if (!load_type)
        return lower_call_arg(arg, s);

    int taddr = lower_expr(arg, s);
    int tout = alloc_temp(s);
    IRInstr *ld = ir_emit(s->mod, IR_LOAD_PTR);
    ld->dest = irop_temp(tout);
    ld->src1 = irop_temp(taddr);
    ld->str_extra = strdup(load_type);
    return tout;
}

/* Emit code for `node`; return the temp ID that holds the result. */
/* ── defer ────────────────────────────────────────────────────────────────────
   `defer stmt;` / `defer { ... }` registers code to run when the enclosing
   function returns, in reverse order of registration, if control actually
   passed through the defer statement. Each one gets a hidden bool local that
   is cleared at function entry and set where the `defer` statement sits;
   every exit (each `return`, and falling off the end) tests the flags and runs
   the bodies of the ones that are set. A defer inside a loop still runs just
   once, at function exit. Deferred code runs before the function's locals go
   away, so it can use them. It does not run if the process exits or panics. */

static void collect_defers(ASTNode *n, LowerState *s);

static void collect_defers_list(ASTNode **list, int count, LowerState *s) {
    for (int i = 0; i < count; i++) collect_defers(list[i], s);
}

static void collect_defers(ASTNode *n, LowerState *s) {
    if (!n) return;
    switch (n->type) {
    case NODE_DEFER: {
        DeferNode *d = (DeferNode *)n;
        if (s->defer_count < 32) {
            snprintf(d->flag, sizeof(d->flag), "__defer_flag_%d", s->defer_count);
            s->defers[s->defer_count++] = d;
        }
        break;
    }
    case NODE_IF: {
        IfNode *x = (IfNode *)n;
        collect_defers_list(x->then_body, x->then_count, s);
        collect_defers_list(x->else_body, x->else_count, s);
        break;
    }
    case NODE_WHILE:  { WhileNode *x = (WhileNode *)n;   collect_defers_list(x->body, x->body_count, s); break; }
    case NODE_FOR:    { ForNode *x = (ForNode *)n;       collect_defers_list(x->body, x->body_count, s); break; }
    case NODE_FOR_IN: { ForInNode *x = (ForInNode *)n;   collect_defers_list(x->body, x->body_count, s); break; }
    case NODE_UNSAFE: { UnsafeBlockNode *x = (UnsafeBlockNode *)n; collect_defers_list(x->body, x->body_count, s); break; }
    case NODE_SWITCH: {
        SwitchNode *x = (SwitchNode *)n;
        for (int i = 0; i < x->case_count; i++)
            collect_defers_list(x->cases[i]->body, x->cases[i]->body_count, s);
        break;
    }
    default: break;
    }
}

/* Emit the bodies of every registered defer whose flag is set, newest first. */
static void emit_defers(LowerState *s) {
    if (s->defer_count == 0 || s->defer_emitting) return;
    s->defer_emitting = 1;
    for (int i = s->defer_count - 1; i >= 0; i--) {
        DeferNode *d = s->defers[i];
        int lbl_skip = alloc_label(s);
        int tf = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tf); lv->str_extra = strdup(d->flag); }
        { IRInstr *j = ir_emit(s->mod, IR_JUMP_UNLESS); j->src1 = irop_temp(tf); j->src2 = irop_label(lbl_skip); }
        lower_stmts(d->body, d->body_count, s);
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_skip); }
    }
    s->defer_emitting = 0;
}

/* arena_free(&__arena__) for the current function. Emitted before EVERY
   return, not just the last one: an early `return` inside an `if` used to skip
   it, leaking the function's arena block on each such call. */
static void arena_glue_note(LowerState *s, int first_idx) {
    for (int i = first_idx; i < s->mod->instr_count; i++) {
        if (s->arena_glue_count == s->arena_glue_cap) {
            s->arena_glue_cap = s->arena_glue_cap ? s->arena_glue_cap * 2 : 16;
            s->arena_glue = realloc(s->arena_glue, s->arena_glue_cap * sizeof(int));
        }
        s->arena_glue[s->arena_glue_count++] = i;
    }
}

static void emit_arena_free(LowerState *s) {
    int glue_start = s->mod->instr_count;
    int t_aptr = alloc_temp(s);
    IRInstr *addrof = ir_emit(s->mod, IR_ADDROF);
    addrof->dest      = irop_temp(t_aptr);
    addrof->str_extra = strdup("__arena__");
    IRInstr *free_call = ir_emit(s->mod, IR_CALL);
    free_call->str_extra = strdup("arena_free");
    free_call->dest      = irop_temp(alloc_temp(s));
    free_call->args      = malloc(sizeof(IROperand));
    free_call->args[0]   = irop_temp(t_aptr);
    free_call->arg_count = 1;
    arena_glue_note(s, glue_start);
}

/* The program being lowered, so a call site can look its callee up and fill
   in default argument values (see lower_find_func / the general call path). */
static ProgramNode *g_lower_prog = NULL;

static FuncNode *lower_find_func(const char *name) {
    if (!g_lower_prog || !name) return NULL;
    for (int i = 0; i < g_lower_prog->decl_count; i++) {
        ASTNode *d = g_lower_prog->declarations[i];
        if (d && d->type == NODE_FUNC && ((FuncNode *)d)->name &&
            strcmp(((FuncNode *)d)->name, name) == 0)
            return (FuncNode *)d;
    }
    return NULL;
}

/* IR opcode for a compound-assignment operator ("+=", "<<=", ...).
   `%=` and the bitwise/shift forms used to fall through to IR_ADD, silently
   compiling `x %= 4` as `x += 4`. */
static IROpcode compound_assign_opcode(const char *op) {
    if (strcmp(op, "+=")  == 0) return IR_ADD;
    if (strcmp(op, "-=")  == 0) return IR_SUB;
    if (strcmp(op, "*=")  == 0) return IR_MUL;
    if (strcmp(op, "/=")  == 0) return IR_DIV;
    if (strcmp(op, "%=")  == 0) return IR_MOD;
    if (strcmp(op, "&=")  == 0) return IR_BITAND;
    if (strcmp(op, "|=")  == 0) return IR_BITOR;
    if (strcmp(op, "^=")  == 0) return IR_BITXOR;
    if (strcmp(op, "<<=") == 0) return IR_SHL;
    if (strcmp(op, ">>=") == 0) return IR_SHR;
    return IR_ADD;
}

/* Compound assignment through a field / element / pointer (`a[i] += e`,
   `p.x -= e`, `*p |= e`) is parsed as a plain store of `target op e` where
   the target's sub-expressions are the SAME AST nodes in the store and in the
   read. Lowering both would evaluate them twice, so `a[i++] += 1` bumped i
   twice and `a[next()] += 1` called next() twice. This evaluates each impure
   sub-expression once into a temp and points both uses at it (restoring the
   AST afterwards, in case it is lowered again).
   Returns 1 and stores the statement's result temp when it handled `node`. */
static int lower_expr_is_pure(ASTNode *n) {
    if (!n) return 1;
    switch (n->type) {
    case NODE_LITERAL: case NODE_IDENTIFIER: case NODE_TEMP_REF: return 1;
    case NODE_MEMBER_ACCESS: return lower_expr_is_pure(((MemberAccessNode *)n)->object);
    case NODE_INDEX: return lower_expr_is_pure(((IndexNode *)n)->object) &&
                            lower_expr_is_pure(((IndexNode *)n)->index);
    case NODE_BINARY_OP: return lower_expr_is_pure(((BinaryOpNode *)n)->left) &&
                                lower_expr_is_pure(((BinaryOpNode *)n)->right);
    case NODE_UNARY_OP: {
        UnaryOpNode *u = (UnaryOpNode *)n;
        return strcmp(u->op, "++") && strcmp(u->op, "--") && lower_expr_is_pure(u->operand);
    }
    default: return 0;
    }
}

static ASTNode *make_temp_ref(ASTNode *like, int temp) {
    TempRefNode *r = calloc(1, sizeof(TempRefNode));
    r->base.type = NODE_TEMP_REF;
    r->base.line = like->line;
    r->base.resolved_type = like->resolved_type;
    r->temp = temp;
    return (ASTNode *)r;
}

static int lower_hoist_compound(ASTNode *node, LowerState *s, int *result, int as_stmt) {
    ASTNode **slots[2][2] = {{0}}; /* {use in the store, use in the read} */
    int nslots = 0;
    if (node->type == NODE_INDEX_ASSIGN) {
        IndexAssignNode *ia = (IndexAssignNode *)node;
        if (!ia->value || ia->value->type != NODE_BINARY_OP) return 0;
        BinaryOpNode *bo = (BinaryOpNode *)ia->value;
        if (!bo->left || bo->left->type != NODE_INDEX) return 0;
        IndexNode *rd = (IndexNode *)bo->left;
        if (rd->object != ia->object || rd->index != ia->index) return 0;
        if (!lower_expr_is_pure(ia->index)) { slots[nslots][0] = &ia->index; slots[nslots++][1] = &rd->index; }
        if (ia->object->type == NODE_FUNC_CALL || ia->object->type == NODE_METHOD_CALL) {
            slots[nslots][0] = &ia->object; slots[nslots++][1] = &rd->object;
        }
    } else if (node->type == NODE_MEMBER_ASSIGN) {
        MemberAssignNode *ma = (MemberAssignNode *)node;
        if (!ma->object || !ma->value || ma->value->type != NODE_BINARY_OP) return 0;
        BinaryOpNode *bo = (BinaryOpNode *)ma->value;
        if (!bo->left || bo->left->type != NODE_MEMBER_ACCESS) return 0;
        MemberAccessNode *rd = (MemberAccessNode *)bo->left;
        if (rd->object != ma->object) return 0;
        if (ma->object->type == NODE_FUNC_CALL || ma->object->type == NODE_METHOD_CALL) {
            slots[nslots][0] = &ma->object; slots[nslots++][1] = &rd->object;
        }
    } else if (node->type == NODE_BINARY_OP && !strcmp(((BinaryOpNode *)node)->op, "deref_store")) {
        BinaryOpNode *st = (BinaryOpNode *)node;
        if (!st->right || st->right->type != NODE_BINARY_OP) return 0;
        BinaryOpNode *bo = (BinaryOpNode *)st->right;
        if (!bo->left || bo->left->type != NODE_UNARY_OP) return 0;
        UnaryOpNode *rd = (UnaryOpNode *)bo->left;
        if (strcmp(rd->op, "deref") || rd->operand != st->left) return 0;
        if (!lower_expr_is_pure(st->left)) { slots[nslots][0] = &st->left; slots[nslots++][1] = &rd->operand; }
    } else {
        return 0;
    }
    if (nslots == 0) return 0;

    ASTNode *orig[2];
    for (int i = 0; i < nslots; i++) {
        orig[i] = *slots[i][0];
        int t = lower_expr(orig[i], s);
        ASTNode *ref = make_temp_ref(orig[i], t);
        *slots[i][0] = ref;
        *slots[i][1] = ref;
    }
    if (as_stmt) lower_stmt(node, s);
    else         *result = lower_expr(node, s);
    for (int i = 0; i < nslots; i++) {
        free(*slots[i][0]);
        *slots[i][0] = orig[i];
        *slots[i][1] = orig[i];
    }
    return 1;
}

/* ── closures ────────────────────────────────────────────────────────────────
   A typed fn value is a bare code address, or a closure record's address + 1
   (record = {code, captured words...}, 8-aligned). See stdlib/mem.hy. */

static int lower_call_named(LowerState *s, const char *fn, int *args, int nargs) {
    int t = alloc_temp(s);
    IROperand *ops = nargs ? malloc(nargs * sizeof(IROperand)) : NULL;
    for (int i = 0; i < nargs; i++) ops[i] = irop_temp(args[i]);
    IRInstr *c = ir_emit(s->mod, IR_CALL);
    c->dest = irop_temp(t); c->str_extra = strdup(fn); c->args = ops; c->arg_count = nargs;
    return t;
}

static int lower_binop(LowerState *s, IROpcode op, int a, int b) {
    int t = alloc_temp(s);
    IRInstr *i = ir_emit(s->mod, op);
    i->dest = irop_temp(t); i->src1 = irop_temp(a); i->src2 = irop_temp(b);
    return t;
}

static int lower_const(LowerState *s, long v) {
    int t = alloc_temp(s);
    IRInstr *i = ir_emit(s->mod, IR_CONST_INT);
    i->dest = irop_temp(t); i->src1 = irop_const_int(v);
    return t;
}

/* The code address to call for a typed fn value `tf`, and (via *rec) the record
   to hand the callee: tag = tf & 1; rec = tf - tag; code = tag ? *rec : tf.
   Reading *rec is harmless for a bare address (it is readable code). */
static int lower_closure_code(LowerState *s, int tf, int *rec) {
    int tag  = lower_binop(s, IR_BITAND, tf, lower_const(s, 1));
    int r    = lower_binop(s, IR_SUB, tf, tag);
    int ld   = alloc_temp(s);
    IRInstr *l = ir_emit(s->mod, IR_LOAD_PTR);
    l->dest = irop_temp(ld); l->src1 = irop_temp(r); l->str_extra = strdup("int");
    /* tf + tag * (loaded - tf) */
    int diff = lower_binop(s, IR_SUB, ld, tf);
    int code = lower_binop(s, IR_ADD, tf, lower_binop(s, IR_MUL, tag, diff));
    if (rec) *rec = r;
    return code;
}

/* ── does a closure bound to local `name` stay in this function? ─────────── */
typedef struct { const char *name; int escapes; } LamEsc;
static void lam_mention(ASTNode *n, void *ud) {
    LamEsc *e = ud;
    if (n->type == NODE_IDENTIFIER && !strcmp(((IdentifierNode *)n)->name, e->name)) e->escapes = 1;
    else if (n->type == NODE_FUNC_CALL && ((FuncCallNode *)n)->name && !strcmp(((FuncCallNode *)n)->name, e->name)) e->escapes = 1;
    else if (n->type == NODE_INTERP_STRING) {
        InterpStringNode *is = (InterpStringNode *)n;
        for (int i = 0; i < is->seg_count; i++)
            if (is->segments[i].is_expr && strstr(is->segments[i].text, e->name)) e->escapes = 1;
    }
}
static void lam_use(ASTNode *n, void *ud) {
    LamEsc *e = ud;
    if (n->type == NODE_IDENTIFIER && !strcmp(((IdentifierNode *)n)->name, e->name)) e->escapes = 1;   /* passed, returned, stored */
    else if (n->type == NODE_ASSIGN && !strcmp(((AssignNode *)n)->var_name, e->name)) e->escapes = 1;
    else if (n->type == NODE_INTERP_STRING) lam_mention(n, ud);
    else if (n->type == NODE_LAMBDA) {
        /* captured by a nested closure: a copy of the record pointer */
        LambdaNode *ln = (LambdaNode *)n;
        for (int i = 0; i < ln->body_count; i++) ast_walk(ln->body[i], lam_mention, e);
    }
}
static int lower_closure_escapes(LowerState *s, const char *name) {
    LamEsc e = { name, 0 };
    for (int i = 0; i < s->cur_body_count; i++) ast_walk(s->cur_body[i], lam_use, &e);
    return e.escapes;
}

/* Emit an indirect call: `tf` holds the function address, `callee_type` (may be
   NULL for an untyped usize pointer) supplies parameter kinds and the result kind. */
static int lower_indirect_call(int tf, ASTNode **args, int argc, const Type *callee_type, LowerState *s) {
    int t = alloc_temp(s);
    if (callee_type && callee_type->is_fn) {
        int rec;
        tf = lower_closure_code(s, tf, &rec);
        lower_call_named(s, "hylian_clo_set", &rec, 1);   /* the callee reads it first thing */
    }
    IROperand *arg_ops = argc > 0 ? malloc(argc * sizeof(IROperand)) : NULL;
    for (int i = 0; i < argc; i++) {
        int ta = lower_call_arg(args[i], s);
        /* a typed pointer knows its parameter kinds: convert int<->float
           so each argument lands in the register class the callee reads */
        if (callee_type && i < callee_type->elem_type_count) {
            int pk = tc_type_param_kind(&callee_type->elem_types[i]);
            const char *an = args[i]->resolved_type.kind == TYPE_SIMPLE ? args[i]->resolved_type.name : NULL;
            int ak = 0;
            if (an) {
                if (!strcmp(an, "float") || !strcmp(an, "double") || !strcmp(an, "float64")) ak = 2;
                else if (!strcmp(an, "float32")) ak = 4;
                else if (strcmp(an, "unknown") && strcmp(an, "auto") && strcmp(an, "str") &&
                         strcmp(an, "void") && strcmp(an, "Error")) ak = 1;
            }
            if (args[i]->type == NODE_LITERAL && ((LiteralNode *)args[i])->lit_type == LIT_FLOAT) ak = 2;
            const char *conv = NULL;
            if (pk == 2 && ak != 2 && ak != 0) conv = "float";
            else if (pk == 4 && ak != 4 && ak != 0) conv = "float32";
            else if (pk == 1 && (ak == 2 || ak == 4)) conv = "int";
            if (conv) {
                int tc = alloc_temp(s);
                IRInstr *c = ir_emit(s->mod, IR_CAST);
                c->dest = irop_temp(tc); c->src1 = irop_temp(ta); c->str_extra = strdup(conv);
                ta = tc;
            }
        }
        arg_ops[i] = irop_temp(ta);
    }
    /* A pointer to a Hylian function returning a struct by value: pass the
       hidden result buffer first, as a direct call does. The buffer's address
       is the call's value. */
    if (callee_type && callee_type->fn_ret && lower_is_value_struct(s, callee_type->fn_ret)) {
        char nm[64];
        snprintf(nm, sizeof(nm), "__sret_%d", alloc_label(s));
        emit_alloca(s, nm, callee_type->fn_ret->name, TYPE_SIMPLE);
        int sret_t = alloc_temp(s);
        IRInstr *af = ir_emit(s->mod, IR_ADDROF);
        af->dest = irop_temp(sret_t);
        af->str_extra = strdup(nm);
        IROperand *na = malloc((argc + 1) * sizeof(IROperand));
        na[0] = irop_temp(sret_t);
        for (int i = 0; i < argc; i++) na[i + 1] = arg_ops[i];
        free(arg_ops);
        arg_ops = na;
        argc++;
        t = sret_t;
    }
    IRInstr *ins = ir_emit(s->mod, IR_CALL);
    ins->dest      = irop_temp(t);
    ins->src1      = irop_temp(tf);
    ins->str_extra = NULL;
    ins->args      = arg_ops;
    ins->arg_count = argc;
    /* the pointer's declared result type picks the result register
       (xmm0 for a float, narrowed for a small int) */
    if (callee_type && callee_type->fn_ret)
        ins->extra_int = tc_type_return_flags(callee_type->fn_ret);
    return t;
}


/* Branch on a condition without materialising a bool: `a && b` / `a || b` become chains of
   jumps (so `while (i < n && x < 4.0)` is two compare-and-branch pairs). Same operand order
   and short-circuiting as the value form in lower_expr. */
static void lower_jump_if(ASTNode *c, int lbl, LowerState *s, int when_true) {
    if (c && c->type == NODE_BINARY_OP) {
        BinaryOpNode *b = (BinaryOpNode *)c;
        int is_and = strcmp(b->op, "&&") == 0, is_or = strcmp(b->op, "||") == 0;
        if (is_and || is_or) {
            if (is_and == !when_true) {          /* (a&&b) jump-if-false, (a||b) jump-if-true: either leg goes to lbl */
                lower_jump_if(b->left, lbl, s, when_true);
                lower_jump_if(b->right, lbl, s, when_true);
            } else {                             /* (a&&b) jump-if-true, (a||b) jump-if-false: the left leg can skip the rest */
                int skip = alloc_label(s);
                lower_jump_if(b->left, skip, s, !when_true);
                lower_jump_if(b->right, lbl, s, when_true);
                IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(skip);
            }
            return;
        }
    }
    int tc = lower_expr(c, s);
    IRInstr *j = ir_emit(s->mod, when_true ? IR_JUMP_IF : IR_JUMP_UNLESS);
    j->src1 = irop_temp(tc); j->src2 = irop_label(lbl);
}

static int lower_expr(ASTNode *node, LowerState *s) {
    if (!node) {
        int t = alloc_temp(s);
        IRInstr *ins = ir_emit(s->mod, IR_CONST_NIL);
        ins->dest = irop_temp(t);
        return t;
    }

    {
        int hoisted;
        if (lower_hoist_compound(node, s, &hoisted, 0)) return hoisted;
    }

    switch (node->type) {

    case NODE_TEMP_REF:
        return ((TempRefNode *)node)->temp;

    case NODE_LAMBDA: {
        LambdaNode *ln = (LambdaNode *)node;
        FuncNode *lf = ln->lifted;
        int code = alloc_temp(s);
        IRInstr *af = ir_emit(s->mod, IR_ADDROF_FN);
        af->dest = irop_temp(code); af->str_extra = strdup(lf->name);
        if (lf->cap_count == 0) return code;      /* nothing to carry: a bare function */
        int size = 8 * (1 + lf->cap_count);
        int rec;
        if (ln->heap) {
            int sz = lower_const(s, size);
            rec = lower_call_named(s, "hylian_closure_alloc", &sz, 1);
        } else {
            const char *img = lower_image_class(s, size);
            char nm[64];
            snprintf(nm, sizeof nm, "__clo_%d", alloc_label(s));
            emit_alloca(s, nm, img, TYPE_SIMPLE);
            rec = alloc_temp(s);
            IRInstr *a = ir_emit(s->mod, IR_ADDROF);
            a->dest = irop_temp(rec); a->str_extra = strdup(nm);
        }
        IRInstr *st = ir_emit(s->mod, IR_STORE_PTR);
        st->src1 = irop_temp(rec); st->src2 = irop_temp(code); st->str_extra = strdup("int");
        for (int i = 0; i < lf->cap_count; i++) {
            IdentifierNode id = {0};
            id.base.type = NODE_IDENTIFIER; id.base.resolved_type = lf->cap_types[i];
            id.name = lf->cap_names[i];
            int v = lower_expr((ASTNode *)&id, s);
            int slot = lower_binop(s, IR_ADD, rec, lower_const(s, 8 * (i + 1)));
            IRInstr *sv = ir_emit(s->mod, IR_STORE_PTR);
            sv->src1 = irop_temp(slot); sv->src2 = irop_temp(v); sv->str_extra = strdup("int");
        }
        return lower_binop(s, IR_ADD, rec, lower_const(s, 1));
    }

    case NODE_LITERAL: {
        LiteralNode *lit = (LiteralNode *)node;
        int t = alloc_temp(s);
        if (lit->lit_type == LIT_INT) {
            IRInstr *ins = ir_emit(s->mod, IR_CONST_INT);
            ins->dest = irop_temp(t);
            ins->src1 = irop_const_int(atol(lit->value));
        } else if (lit->lit_type == LIT_STRING) {
            /* Strip surrounding quotes */
            const char *v = lit->value;
            size_t len = strlen(v);
            char *unquoted = malloc(len + 1);
            if (len >= 2 && v[0] == '"' && v[len-1] == '"') {
                memcpy(unquoted, v + 1, len - 2);
                unquoted[len - 2] = '\0';
            } else {
                strcpy(unquoted, v);
            }
            IRInstr *ins = ir_emit(s->mod, IR_CONST_STR);
            ins->dest = irop_temp(t);
            ins->src1 = irop_const_str(unquoted); /* ownership transferred */
        } else if (lit->lit_type == LIT_BOOL) {
            IRInstr *ins = ir_emit(s->mod, IR_CONST_BOOL);
            ins->dest    = irop_temp(t);
            ins->src1    = irop_const_bool(strcmp(lit->value, "true") == 0 ? 1 : 0);
        } else if (lit->lit_type == LIT_NIL) {
            IRInstr *ins = ir_emit(s->mod, IR_CONST_NIL);
            ins->dest    = irop_temp(t);
        } else if (lit->lit_type == LIT_FLOAT) {
            IRInstr *ins = ir_emit(s->mod, IR_CONST_FLOAT);
            ins->dest = irop_temp(t);
            ins->src1 = irop_const_float(atof(lit->value));
        } else {
            /* unknown literal kind — zero */
            IRInstr *ins = ir_emit(s->mod, IR_CONST_INT);
            ins->dest = irop_temp(t);
            ins->src1 = irop_const_int(0);
        }
        return t;
    }

    case NODE_IDENTIFIER: {
        IdentifierNode *id = (IdentifierNode *)node;

        /* Bare field reference inside a method: `x` means `self.x`.
           Checked before the local-static and plain-variable paths, but only
           when nothing closer shadows it — a real local or parameter of the
           same name wins, which is why this runs after ALLOCA registration
           has already happened for those. */
        if (lower_is_self_field(s, id->name))
            return lower_load_self_field(s, id->name);

        int t = alloc_temp(s);
        /* If this identifier is a function-local static, emit LOAD_VAR for
         * the mangled .data label so codegen uses [rel __static_N__name]. */
        const LocalStaticAlias *lsa = lower_find_local_static(s, id->name);
        const char *resolved_name = lsa ? lsa->mangled_name : id->name;
        IRInstr *ins  = ir_emit(s->mod, IR_LOAD_VAR);
        ins->dest     = irop_temp(t);
        ins->str_extra = strdup(resolved_name);
        return t;
    }

    case NODE_TERNARY: {
        /* cond ? a : b - only the chosen arm is evaluated. Both arms store
           into a synthesised local (same merge trick as && / ||). */
        TernaryNode *tn = (TernaryNode *)node;
        int lbl_else = alloc_label(s);
        int lbl_end  = alloc_label(s);
        char nm[32]; snprintf(nm, sizeof(nm), "__tern_%d", lbl_end);
        const char *tname = NULL;
        if (tn->base.resolved_type.kind == TYPE_SIMPLE && tn->base.resolved_type.name &&
            strcmp(tn->base.resolved_type.name, "void") != 0)
            tname = tn->base.resolved_type.name;
        emit_alloca(s, nm, tname, TYPE_SIMPLE);
        int tc = lower_expr(tn->cond, s);
        { IRInstr *j = ir_emit(s->mod, IR_JUMP_UNLESS); j->src1 = irop_temp(tc); j->src2 = irop_label(lbl_else); }
        int ta = lower_expr(tn->then_expr, s);
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(nm); sv->src1 = irop_temp(ta); }
        { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_end); }
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_else); }
        int tb = lower_expr(tn->else_expr, s);
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(nm); sv->src1 = irop_temp(tb); }
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
        int t = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(t); lv->str_extra = strdup(nm); }
        return t;
    }

    case NODE_BINARY_OP: {
        BinaryOpNode *bin = (BinaryOpNode *)node;
        const char *op = bin->op;
        if (bin->overload) return lower_expr(bin->overload, s);

        /* Short-circuit && */
        if (strcmp(op, "&&") == 0) {
            int lbl_false = alloc_label(s);
            int lbl_end   = alloc_label(s);
            /* synthesised local to merge branches */
            char nm[32]; snprintf(nm, sizeof(nm), "__and_%d", lbl_end);
            emit_alloca(s, nm, "bool", TYPE_SIMPLE);
            {
                IRInstr *z = ir_emit(s->mod, IR_STORE_VAR);
                z->str_extra = strdup(nm); z->src1 = irop_const_bool(0);
            }
            int tl = lower_expr(bin->left, s);
            { IRInstr *j = ir_emit(s->mod, IR_JUMP_UNLESS); j->src1 = irop_temp(tl); j->src2 = irop_label(lbl_false); }
            int tr = lower_expr(bin->right, s);
            { IRInstr *j = ir_emit(s->mod, IR_JUMP_UNLESS); j->src1 = irop_temp(tr); j->src2 = irop_label(lbl_false); }
            { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(nm); sv->src1 = irop_const_bool(1); }
            { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_end); }
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_false); }
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
            int t = alloc_temp(s);
            { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(t); lv->str_extra = strdup(nm); }
            return t;
        }

        /* Short-circuit || */
        if (strcmp(op, "||") == 0) {
            int lbl_true = alloc_label(s);
            int lbl_end  = alloc_label(s);
            char nm[32]; snprintf(nm, sizeof(nm), "__or_%d", lbl_end);
            emit_alloca(s, nm, "bool", TYPE_SIMPLE);
            { IRInstr *z = ir_emit(s->mod, IR_STORE_VAR); z->str_extra = strdup(nm); z->src1 = irop_const_bool(0); }
            int tl = lower_expr(bin->left, s);
            { IRInstr *j = ir_emit(s->mod, IR_JUMP_IF); j->src1 = irop_temp(tl); j->src2 = irop_label(lbl_true); }
            int tr = lower_expr(bin->right, s);
            { IRInstr *j = ir_emit(s->mod, IR_JUMP_IF); j->src1 = irop_temp(tr); j->src2 = irop_label(lbl_true); }
            { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_end); }
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_true); }
            { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(nm); sv->src1 = irop_const_bool(1); }
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
            int t = alloc_temp(s);
            { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(t); lv->str_extra = strdup(nm); }
            return t;
        }

        /* Standard binary */
        /* volatile_store: emit IR_STORE_VOLATILE — result is unused */
        if (strcmp(op, "volatile_store") == 0) {
            int tptr = lower_expr(bin->left, s);
            int tval = lower_expr(bin->right, s);
            int t    = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_STORE_VOLATILE);
            ins->src1 = irop_temp(tptr);
            ins->src2 = irop_temp(tval);
            ins->dest = irop_temp(t);
            return t;
        }
        /* deref_store: *ptr = val — plain (non-volatile) pointer write */
        if (strcmp(op, "deref_store") == 0) {
            int tptr = lower_expr(bin->left, s);
            int tval = lower_expr(bin->right, s);
            int t    = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_STORE_PTR);
            ins->src1 = irop_temp(tptr);
            ins->src2 = irop_temp(tval);
            ins->dest = irop_temp(t);
            /* Propagate the stored-value type for sized-store codegen.
             * LHS resolved_type may be unpopulated for UnaryOpNode store paths,
             * so prefer the RHS value type which typecheck always annotates. */
            const char *vtype = (bin->right && bin->right->resolved_type.name
                                 && bin->right->resolved_type.name[0])
                                ? bin->right->resolved_type.name
                                : (bin->left && bin->left->resolved_type.name
                                   && bin->left->resolved_type.name[0]
                                   ? bin->left->resolved_type.name : NULL);
            /* A store through a pointer to a narrow integer writes exactly that many bytes,
               whatever the value's own type is: `*(uint8*)p = 0` stores one byte, not the eight
               an untyped literal 0 would. */
            if (bin->left && bin->left->resolved_type.kind == TYPE_RAWPTR &&
                bin->left->resolved_type.elem_type_count == 1) {
                const Type *pt = &bin->left->resolved_type.elem_types[0];
                static const char *narrow[] = {"int8", "uint8", "int16", "uint16", "int32", "uint32", "bool", NULL};
                for (int k = 0; pt->kind == TYPE_SIMPLE && pt->name && narrow[k]; k++)
                    if (!strcmp(pt->name, narrow[k])) { vtype = narrow[k]; break; }
            }
            if (vtype)
                ins->str_extra = strdup(vtype);
            if (!ins->str_extra)
                ins->str_extra = strdup("int"); /* fallback: type not propagated */
            return t;
        }

        /* cast<T>(expr) — represented as binary_op("cast", expr, LIT_STRING(typename)) */
        if (strcmp(op, "cast") == 0) {
            int te = lower_expr(bin->left, s);
            int t  = alloc_temp(s);
            /* right child is a LiteralNode carrying the type name as a string */
            const char *tname = "void";
            if (bin->right && bin->right->type == NODE_LITERAL) {
                LiteralNode *lt = (LiteralNode *)bin->right;
                tname = lt->value ? lt->value : "void";
                /* strip quotes if present */
                size_t tlen = strlen(tname);
                if (tlen >= 2 && tname[0] == '"' && tname[tlen-1] == '"') {
                    char *uq = malloc(tlen - 1);
                    memcpy(uq, tname + 1, tlen - 2);
                    uq[tlen - 2] = '\0';
                    IRInstr *ins = ir_emit(s->mod, IR_CAST);
                    ins->dest      = irop_temp(t);
                    ins->src1      = irop_temp(te);
                    ins->str_extra = uq;
                    return t;
                }
            }
            IRInstr *ins = ir_emit(s->mod, IR_CAST);
            ins->dest      = irop_temp(t);
            ins->src1      = irop_temp(te);
            ins->str_extra = strdup(tname);
            return t;
        }

        /* String concatenation: `+` between (at least one) string operand is
           not numeric addition — route to the runtime `concat(str,str)`
           helper (stdlib/string.hy). Previously this fell straight into the
           generic numeric path below and emitted IR_ADD directly on the raw
           string pointers, i.e. it added two pointer *addresses* together
           and called the (garbage) result a string — which then crashed the
           moment anything tried to read it (e.g. `println("a" + b)`). */
        if (strcmp(op, "+") == 0) {
            int left_is_str  = bin->left  && bin->left->resolved_type.name  &&
                                strcmp(bin->left->resolved_type.name, "str") == 0;
            int right_is_str = bin->right && bin->right->resolved_type.name &&
                                strcmp(bin->right->resolved_type.name, "str") == 0;
            /* Require BOTH sides to be str: `concat(str,str)` isn't safe to
               call with a mismatched (e.g. int) operand, so a str+non-str
               `+` falls through to the numeric path below unchanged rather
               than risk passing the wrong type into concat's argument slot. */
            if (left_is_str && right_is_str) {
                int tl2 = lower_expr(bin->left, s);
                int tr2 = lower_expr(bin->right, s);
                int t2  = alloc_temp(s);
                IROperand *arg_ops = malloc(2 * sizeof(IROperand));
                arg_ops[0] = irop_temp(tl2);
                arg_ops[1] = irop_temp(tr2);
                IRInstr *ins = ir_emit(s->mod, IR_CALL);
                ins->dest      = irop_temp(t2);
                ins->str_extra = strdup("hylian_str_concat");
                ins->args      = arg_ops;
                ins->arg_count = 2;
                return t2;
            }
        }

        /* String ordering compares the bytes, not the two addresses:
           `a < b` is `hylian_str_cmp(a, b) < 0`. */
        if ((op[0] == '<' || op[0] == '>') && op[1] != op[0] &&
            bin->left && bin->left->resolved_type.name && !strcmp(bin->left->resolved_type.name, "str") &&
            bin->right && bin->right->resolved_type.name && !strcmp(bin->right->resolved_type.name, "str")) {
            int args[2];
            args[0] = lower_expr(bin->left, s);
            args[1] = lower_expr(bin->right, s);
            int tcmp = lower_call_named(s, "hylian_str_cmp", args, 2);
            int tzero = alloc_temp(s);
            IRInstr *z = ir_emit(s->mod, IR_CONST_INT);
            z->dest = irop_temp(tzero); z->src1 = irop_const_int(0);
            int tres = alloc_temp(s);
            IRInstr *c = ir_emit(s->mod, !strcmp(op, "<") ? IR_LT : !strcmp(op, "<=") ? IR_LE :
                                         !strcmp(op, ">") ? IR_GT : IR_GE);
            c->dest = irop_temp(tres); c->src1 = irop_temp(tcmp); c->src2 = irop_temp(tzero);
            return tres;
        }

        /* String equality: `==`/`!=` between two str operands is NOT a
           pointer compare — two distinct heap allocations holding the same
           bytes (e.g. a runtime `args[1]` next to a `"cat"` literal) are
           never the same pointer, so `args[1] == "cat"` was always false no
           matter what args[1] actually held. Route through the runtime's
           `hylian_str_eq` (byte-for-byte compare, always linked - it used to
           call std.string's `equals`, an undefined symbol unless the program
           happened to include it), mirroring the `+`
           concat special case above. `!=` reuses the same call and negates
           the result with IR_NOT. */
        if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0) {
            int left_is_str  = bin->left  && bin->left->resolved_type.name  &&
                                strcmp(bin->left->resolved_type.name, "str") == 0;
            int right_is_str = bin->right && bin->right->resolved_type.name &&
                                strcmp(bin->right->resolved_type.name, "str") == 0;
            if (left_is_str && right_is_str) {
                int tl2 = lower_expr(bin->left, s);
                int tr2 = lower_expr(bin->right, s);
                int t2  = alloc_temp(s);
                IROperand *arg_ops = malloc(2 * sizeof(IROperand));
                arg_ops[0] = irop_temp(tl2);
                arg_ops[1] = irop_temp(tr2);
                IRInstr *ins = ir_emit(s->mod, IR_CALL);
                ins->dest      = irop_temp(t2);
                ins->str_extra = strdup("hylian_str_eq");
                ins->args      = arg_ops;
                ins->arg_count = 2;
                if (strcmp(op, "==") == 0) return t2;
                int t3 = alloc_temp(s);
                IRInstr *notins = ir_emit(s->mod, IR_NOT);
                notins->dest = irop_temp(t3);
                notins->src1 = irop_temp(t2);
                return t3;
            }
        }

        int tl = lower_expr(bin->left, s);
        int tr = lower_expr(bin->right, s);
        int t  = alloc_temp(s);
        IROpcode irop =
            strcmp(op, "+") == 0  ? IR_ADD    :
            strcmp(op, "-") == 0  ? IR_SUB    :
            strcmp(op, "*") == 0  ? IR_MUL    :
            strcmp(op, "/") == 0  ? IR_DIV    :
            strcmp(op, "%") == 0  ? IR_MOD    :
            strcmp(op, "==") == 0 ? IR_EQ     :
            strcmp(op, "!=") == 0 ? IR_NEQ    :
            strcmp(op, "<") == 0  ? IR_LT     :
            strcmp(op, "<=") == 0 ? IR_LE     :
            strcmp(op, ">") == 0  ? IR_GT     :
            strcmp(op, ">=") == 0 ? IR_GE     :
            strcmp(op, "&") == 0  ? IR_BITAND :
            strcmp(op, "|") == 0  ? IR_BITOR  :
            strcmp(op, "^") == 0  ? IR_BITXOR :
            strcmp(op, "<<") == 0 ? IR_SHL    :
            strcmp(op, ">>") == 0 ? IR_SHR    : IR_ADD; /* fallback */
        IRInstr *ins = ir_emit(s->mod, irop);
        ins->dest = irop_temp(t);
        ins->src1 = irop_temp(tl);
        ins->src2 = irop_temp(tr);
        return t;
    }

    case NODE_UNARY_OP: {
        UnaryOpNode *un = (UnaryOpNode *)node;
    if (un->overload) return lower_expr(un->overload, s);
    if (strcmp(un->op, "addrof") == 0) {
        int t = alloc_temp(s);
        IRInstr *ins = ir_emit(s->mod, IR_ADDROF);
        ins->dest = irop_temp(t);
        if (un->operand->type == NODE_IDENTIFIER)
            ins->str_extra = strdup(((IdentifierNode*)un->operand)->name);
        return t;
    }
    if (strcmp(un->op, "deref") == 0) {
        int te = lower_expr(un->operand, s);
        int t  = alloc_temp(s);
        IROpcode irop = un->is_volatile ? IR_LOAD_VOLATILE : IR_LOAD_PTR;
        IRInstr *ins = ir_emit(s->mod, irop);
        ins->dest = irop_temp(t);
        ins->src1 = irop_temp(te);
        /* Record the pointee type so codegen loads the right NUMBER OF BYTES.
           typecheck resolves `*p` to the pointer's element type, so this is
           already available; without passing it down, every deref became an
           8-byte load regardless of the pointer's actual element type. */
        const char *pointee = node->resolved_type.name;
        ins->str_extra = strdup((pointee && pointee[0]) ? pointee : "int");
        return t;
    }
    if (strcmp(un->op, "~") == 0) {
        int te = lower_expr(un->operand, s);
        int t  = alloc_temp(s);
        IRInstr *ins = ir_emit(s->mod, IR_BITNOT);
        ins->dest = irop_temp(t);
        ins->src1 = irop_temp(te);
        return t;
    }
    if (strcmp(un->op, "++") == 0 || strcmp(un->op, "--") == 0) {
        /* `x++`/`x--`/`++x`/`--x`: load, add/sub 1, store back. Postfix
           returns the OLD value; prefix returns the NEW value. Previously
           this fell into the generic unary-op default below, which mapped
           "++"/"--" to IR_NOT (bitwise/logical-not is the only non-NEG
           fallback) — i.e. it computed `x == 0` into a throwaway temp and
           never stored anything back, so `x++` silently never mutated `x`. */
        IROpcode deltaop = strcmp(un->op, "++") == 0 ? IR_ADD : IR_SUB;
        if (un->operand->type == NODE_IDENTIFIER) {
            IdentifierNode *id = (IdentifierNode *)un->operand;
            if (lower_is_self_field(s, id->name)) {
                int told = lower_load_self_field(s, id->name);
                int tnew = alloc_temp(s);
                IRInstr *op_ins = ir_emit(s->mod, deltaop);
                op_ins->dest = irop_temp(tnew);
                op_ins->src1 = irop_temp(told);
                op_ins->src2 = irop_const_int(1);
                lower_store_self_field(s, id->name, tnew);
                return un->postfix ? told : tnew;
            }
            const LocalStaticAlias *_un_lsa = lower_find_local_static(s, id->name);
            const char *_un_name = _un_lsa ? _un_lsa->mangled_name : id->name;
            int told = alloc_temp(s);
            { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(told); lv->str_extra = strdup(_un_name); }
            int tnew = alloc_temp(s);
            IRInstr *op_ins = ir_emit(s->mod, deltaop);
            op_ins->dest = irop_temp(tnew);
            op_ins->src1 = irop_temp(told);
            op_ins->src2 = irop_const_int(1);
            IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR);
            sv->str_extra = strdup(_un_name);
            sv->src1      = irop_temp(tnew);
            return un->postfix ? told : tnew;
        }
        /* Non-identifier operand (e.g. a field/array-index expression): no
           lvalue to store back into with the tools available here. Evaluate
           and produce the incremented value so this at least behaves like a
           read-only `x + 1` instead of silently miscompiling to IR_NOT. */
        int te2 = lower_expr(un->operand, s);
        int t2  = alloc_temp(s);
        IRInstr *ins2 = ir_emit(s->mod, deltaop);
        ins2->dest = irop_temp(t2);
        ins2->src1 = irop_temp(te2);
        ins2->src2 = irop_const_int(1);
        return t2;
    }
    {
        int te2 = lower_expr(un->operand, s);
        int t2  = alloc_temp(s);
        IROpcode unary_irop = strcmp(un->op, "-") == 0 ? IR_NEG : IR_NOT;
        IRInstr *ins2  = ir_emit(s->mod, unary_irop);
        ins2->dest = irop_temp(t2);
        ins2->src1 = irop_temp(te2);
        return t2;
    }
    }

    case NODE_FUNC_CALL: {
        FuncCallNode *call = (FuncCallNode *)node;

        /* ── Err("msg") ────────────────────────────────────────────────── */
        if (strcmp(call->name, "Err") == 0) {
            int t = alloc_temp(s);
            IROperand err_src1 = irop_const_str(strdup("error"));
            if (call->arg_count >= 1) {
                ASTNode *arg = call->args[0];
                if (arg->type == NODE_LITERAL && ((LiteralNode *)arg)->lit_type == LIT_STRING) {
                    LiteralNode *lit = (LiteralNode *)arg;
                    const char *v = lit->value; size_t len = strlen(v);
                    char *uq = malloc(len + 1);
                    if (len >= 2 && v[0] == '"' && v[len-1] == '"') {
                        memcpy(uq, v+1, len-2); uq[len-2] = '\0';
                    } else { strcpy(uq, v); }
                    err_src1 = irop_const_str(uq);
                } else {
                    int ta = lower_expr(arg, s);
                    err_src1 = irop_temp(ta);
                }
            }
            /* optional second argument: an integer error code */
            IROperand err_code = irop_const_int(0);
            if (call->arg_count >= 2)
                err_code = irop_temp(lower_expr(call->args[1], s));
            IRInstr *ins = ir_emit(s->mod, IR_ERR);
            ins->dest = irop_temp(t);
            ins->src1 = err_src1;
            ins->src2 = err_code;
            return t;
        }

        /* ── cli() / sti() ─────────────────────────────────────────────── */
        if (strcmp(call->name, "cli") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_CLI);
            ins->dest = irop_temp(t);
            return t;
        }
        if (strcmp(call->name, "sti") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_STI);
            ins->dest = irop_temp(t);
            return t;
        }
        /* ── enable_interrupts() / disable_interrupts() ──────────────────
           Plain aliases for sti()/cli() (see docs/language/kernel.md's CPU
           Control table) - same IR opcode, just a second spelling. */
        if (strcmp(call->name, "enable_interrupts") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_STI);
            ins->dest = irop_temp(t);
            return t;
        }
        if (strcmp(call->name, "disable_interrupts") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_CLI);
            ins->dest = irop_temp(t);
            return t;
        }
        /* ── hlt() ──────────────────────────────────────────────────────── */
        if (strcmp(call->name, "hlt") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_HLT);
            ins->dest = irop_temp(t);
            return t;
        }

        /* ── lgdt(base, limit) / lidt(base, limit) ─────────────────────────── */
        if (strcmp(call->name, "lgdt") == 0 && call->arg_count >= 2) {
            int tbase  = lower_expr(call->args[0], s);
            int tlimit = lower_expr(call->args[1], s);
            int t      = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_LGDT);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tbase);
            ins->src2 = irop_temp(tlimit);
            return t;
        }
        if (strcmp(call->name, "lidt") == 0 && call->arg_count >= 2) {
            int tbase  = lower_expr(call->args[0], s);
            int tlimit = lower_expr(call->args[1], s);
            int t      = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_LIDT);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tbase);
            ins->src2 = irop_temp(tlimit);
            return t;
        }

        /* ── ltr(selector) ──────────────────────────────────────────────────── */
        if (strcmp(call->name, "ltr") == 0 && call->arg_count >= 1) {
            int tsel = lower_expr(call->args[0], s);
            int t    = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_LTR);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tsel);
            return t;
        }

        /* ── invlpg(vaddr) ──────────────────────────────────────────────────── */
        if (strcmp(call->name, "invlpg") == 0 && call->arg_count >= 1) {
            int tvaddr = lower_expr(call->args[0], s);
            int t      = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_INVLPG);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tvaddr);
            return t;
        }

        /* ── wrmsr(msr, val) / rdmsr(msr) ───────────────────────────────────── */
        if (strcmp(call->name, "wrmsr") == 0 && call->arg_count >= 2) {
            int tmsr = lower_expr(call->args[0], s);
            int tval = lower_expr(call->args[1], s);
            int t    = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_WRMSR);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tmsr);
            ins->src2 = irop_temp(tval);
            return t;
        }
        if (strcmp(call->name, "rdmsr") == 0 && call->arg_count >= 1) {
            int tmsr = lower_expr(call->args[0], s);
            int t    = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_RDMSR);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tmsr);
            return t;
        }

        /* ── read_cr(n) / write_cr(n, val) ────────────────────────────────── */
        if (strcmp(call->name, "read_cr") == 0 && call->arg_count >= 1) {
            long n = 0;
            if (call->args[0]->type == NODE_LITERAL)
                n = atol(((LiteralNode *)call->args[0])->value);
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_READ_CR);
            ins->dest      = irop_temp(t);
            ins->extra_int = (int)n;
            return t;
        }
        if (strcmp(call->name, "write_cr") == 0 && call->arg_count >= 2) {
            long n = 0;
            if (call->args[0]->type == NODE_LITERAL)
                n = atol(((LiteralNode *)call->args[0])->value);
            int tval = lower_expr(call->args[1], s);
            int t    = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_WRITE_CR);
            ins->src1      = irop_temp(tval);
            ins->dest      = irop_temp(t);
            ins->extra_int = (int)n;
            return t;
        }

        /* ── save_regs() / restore_regs() / iret() ─────────────────────────── */
        /* save_regs()          — push all GPRs (for ISRs without an error code) */
        /* save_regs(1)         — push dummy 0 first, then all GPRs              */
        /* restore_regs()       — pop all GPRs                                   */
        /* restore_regs(1)      — discard error-code slot, then pop all GPRs     */
        /* iret()               — iretq                                          */
        if (strcmp(call->name, "save_regs") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_SAVE_REGS);
            ins->dest      = irop_temp(t);
            ins->extra_int = (call->arg_count >= 1) ? 1 : 0;
            return t;
        }
        if (strcmp(call->name, "restore_regs") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_RESTORE_REGS);
            ins->dest      = irop_temp(t);
            ins->extra_int = (call->arg_count >= 1) ? 1 : 0;
            return t;
        }
        if (strcmp(call->name, "iret") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_IRET);
            ins->dest = irop_temp(t);
            return t;
        }
        if (strcmp(call->name, "sysret") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_SYSRET);
            ins->dest = irop_temp(t);
            return t;
        }
        if (strcmp(call->name, "outb") == 0 && call->arg_count >= 2) {
            int tport = lower_expr(call->args[0], s);
            int tval  = lower_expr(call->args[1], s);
            int t     = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_OUTB);
            ins->src1 = irop_temp(tport);
            ins->src2 = irop_temp(tval);
            ins->dest = irop_temp(t);
            return t;
        }
        if (strcmp(call->name, "inb") == 0 && call->arg_count >= 1) {
            int tport = lower_expr(call->args[0], s);
            int t     = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_INB);
            ins->src1 = irop_temp(tport);
            ins->dest = irop_temp(t);
            return t;
        }
        if (strcmp(call->name, "outw") == 0 && call->arg_count >= 2) {
            int tport = lower_expr(call->args[0], s);
            int tval  = lower_expr(call->args[1], s);
            int t     = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_OUTW);
            ins->src1 = irop_temp(tport);
            ins->src2 = irop_temp(tval);
            ins->dest = irop_temp(t);
            return t;
        }
        if (strcmp(call->name, "inw") == 0 && call->arg_count >= 1) {
            int tport = lower_expr(call->args[0], s);
            int t     = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_INW);
            ins->src1 = irop_temp(tport);
            ins->dest = irop_temp(t);
            return t;
        }
        /* ── io_wait() ─────────────────────────────────────────────────────
           Dummy write to an unused POST-code port (0x80) to burn a few
           microseconds - the standard OSDev trick for legacy hardware (PIC,
           PIT, ...) that needs a delay between successive port writes but
           has no clock the CPU can wait on this early in boot. */
        if (strcmp(call->name, "io_wait") == 0) {
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_OUTB);
            ins->src1 = irop_const_int(0x80);
            ins->src2 = irop_const_int(0);
            ins->dest = irop_temp(t);
            return t;
        }

        /* ── memset(ptr, val, count) ────────────────────────────────────── */
        if (strcmp(call->name, "memset") == 0 && call->arg_count >= 3) {
            int tptr   = lower_expr(call->args[0], s);
            int tval   = lower_expr(call->args[1], s);
            int tcount = lower_expr(call->args[2], s);
            int t      = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_MEMSET);
            ins->dest      = irop_temp(t);
            ins->src1      = irop_temp(tptr);
            ins->src2      = irop_temp(tval);
            ins->extra_src = irop_temp(tcount);
            return t;
        }

        /* ── memcpy(dst, src, count) ────────────────────────────────────── */
        if (strcmp(call->name, "memcpy") == 0 && call->arg_count >= 3) {
            int tdst   = lower_expr(call->args[0], s);
            int tsrc   = lower_expr(call->args[1], s);
            int tcount = lower_expr(call->args[2], s);
            int t      = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_MEMCPY);
            ins->dest      = irop_temp(t);
            ins->src1      = irop_temp(tdst);
            ins->src2      = irop_temp(tsrc);
            ins->extra_src = irop_temp(tcount);
            return t;
        }

        /* ── __size_of__(TypeName) ──────────────────────────────────────── */
        if (strcmp(call->name, "__size_of__") == 0 && call->arg_count >= 1) {
            const char *tname = NULL;
            if (call->args[0]->type == NODE_IDENTIFIER)
                tname = ((IdentifierNode *)call->args[0])->name;
            long sz = 8; /* default: pointer/int size */
            if (tname) {
                if (strcmp(tname, "uint8")  == 0 || strcmp(tname, "int8")   == 0) sz = 1;
                else if (strcmp(tname, "uint16") == 0 || strcmp(tname, "int16") == 0) sz = 2;
                else if (strcmp(tname, "uint32") == 0 || strcmp(tname, "int32") == 0) sz = 4;
                else if (strcmp(tname, "uint64") == 0 || strcmp(tname, "int64") == 0) sz = 8;
                else if (strcmp(tname, "usize")  == 0 || strcmp(tname, "isize") == 0) sz = 8;
                else if (strcmp(tname, "int")    == 0) sz = 8;
                else if (strcmp(tname, "bool")   == 0) sz = 8; /* stored in a full slot */
                else if (strcmp(tname, "void")   == 0) sz = 0;
                else if (s->mod && ast_is_class(s->mod->classes, s->mod->class_count, tname)) {
                    /* Classes used to fall through to the default of 8, so
                       __size_of__ of any struct reported one machine word
                       regardless of how many fields it had — useless for the
                       one thing it exists for (sizing a buffer for a struct). */
                    sz = ast_class_byte_size(s->mod->classes, s->mod->class_count, tname);
                }
            }
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_CONST_INT);
            ins->dest = irop_temp(t);
            ins->src1 = irop_const_int(sz);
            return t;
        }
        if (strcmp(call->name, "__clo_cap__") == 0 && call->arg_count == 2) {
            int env = lower_expr(call->args[0], s);
            int off = lower_const(s, 8 * (atoi(((LiteralNode *)call->args[1])->value) + 1));
            int addr = lower_binop(s, IR_ADD, env, off);
            int t = alloc_temp(s);
            IRInstr *l = ir_emit(s->mod, IR_LOAD_PTR);
            l->dest = irop_temp(t); l->src1 = irop_temp(addr);
            l->str_extra = strdup("int");
            return t;
        }
        if (strcmp(call->name, "__addrof_fn__") == 0 && call->arg_count >= 1) {
            const char *fname = NULL;
            if (call->args[0]->type == NODE_IDENTIFIER)
                fname = ((IdentifierNode *)call->args[0])->name;
            int t = alloc_temp(s);
            IRInstr *ins = ir_emit(s->mod, IR_ADDROF_FN);
            ins->dest = irop_temp(t);
            ins->str_extra = fname ? strdup(fname) : strdup("unknown");
            return t;
        }
        /* ── panic("msg") ──────────────────────────────────────────────── */
        if (strcmp(call->name, "panic") == 0) {
            int t = alloc_temp(s);
            IROperand panic_src1 = irop_const_str(strdup("panic"));
            if (call->arg_count >= 1)
                panic_src1 = irop_temp(lower_expr(call->args[0], s));
            IRInstr *ins = ir_emit(s->mod, IR_PANIC);
            ins->dest = irop_temp(t);
            ins->src1 = panic_src1;
            return t;
        }

        /* ── print / println ───────────────────────────────────────────── */
        if (strcmp(call->name, "print") == 0 || strcmp(call->name, "println") == 0) {
            int t = alloc_temp(s);
            IROpcode irop = strcmp(call->name, "print") == 0 ? IR_PRINT : IR_PRINTLN;
            /* Evaluate the argument BEFORE emitting the print instruction so that
               any IR_LOAD_VAR / IR_CONST_* instructions appear first in the stream.
               Also avoids using a stale pointer if ir_emit() reallocates instrs[]. */
            int cat = PRINT_ARG_STR_LIT;
            IROperand src1 = irop_const_str(strdup(""));
            InterpSegment *extra_segs = NULL;
            int extra_seg_count = 0;
            if (call->arg_count >= 1) {
                ASTNode *arg = call->args[0];
                cat = classify_print_arg(arg);
                if (cat == PRINT_ARG_STR_LIT) {
                    LiteralNode *lit = (LiteralNode *)arg;
                    const char *v = lit->value; size_t len = strlen(v);
                    char *uq = malloc(len + 1);
                    if (len >= 2 && v[0] == '"' && v[len-1] == '"') {
                        memcpy(uq, v+1, len-2); uq[len-2] = '\0';
                    } else { strcpy(uq, v); }
                    src1 = irop_const_str(uq);
                } else if (cat == PRINT_ARG_INTERP) {
                    InterpStringNode *istr = (InterpStringNode *)arg;
                    extra_segs      = istr->segments;
                    extra_seg_count = istr->seg_count;
                    src1 = irop_none();
                } else {
                    int ta = lower_expr(arg, s);
                    src1 = irop_temp(ta);
                }
            }
            IRInstr *ins = ir_emit(s->mod, irop);
            ins->dest           = irop_temp(t);
            ins->extra_int      = cat;
            ins->src1           = src1;
            ins->extra_segs     = extra_segs;
            ins->extra_seg_count = extra_seg_count;
            return t;
        }

        /* ── __interp(a, b, ...) - string interpolation ────────────────────
           The lexer rewrites "x = {{x}}!" into __interp("x = ", (x), "!").
           Each argument is turned into a string according to its type and the
           pieces are concatenated left to right. */
        if (strcmp(call->name, "__interp") == 0) {
            int acc = -1;
            for (int i = 0; i < call->arg_count; i++) {
                ASTNode *arg = call->args[i];
                int ta = lower_expr(arg, s);
                const char *tn = (arg->resolved_type.kind == TYPE_SIMPLE) ? arg->resolved_type.name : NULL;
                const char *conv = NULL;
                int is_f32 = 0;
                if (arg->type == NODE_LITERAL && ((LiteralNode *)arg)->lit_type == LIT_STRING) conv = NULL;
                else if (arg->type == NODE_LITERAL && ((LiteralNode *)arg)->lit_type == LIT_FLOAT) conv = "hylian_str_from_float";
                else if (tn && strcmp(tn, "str") == 0) conv = NULL;
                else if (tn && (strcmp(tn, "float") == 0 || strcmp(tn, "double") == 0 || strcmp(tn, "float64") == 0)) conv = "hylian_str_from_float";
                else if (tn && strcmp(tn, "float32") == 0) { conv = "hylian_str_from_float"; is_f32 = 1; }
                else if (tn && strcmp(tn, "bool") == 0) conv = "hylian_str_from_bool";
                else conv = "hylian_str_from_int";
                if (is_f32) {
                    int wide = alloc_temp(s);
                    IRInstr *c = ir_emit(s->mod, IR_CAST);
                    c->dest = irop_temp(wide); c->src1 = irop_temp(ta); c->str_extra = strdup("float");
                    ta = wide;
                }
                if (conv) {
                    int ts = alloc_temp(s);
                    IRInstr *ci = ir_emit(s->mod, IR_CALL);
                    ci->dest = irop_temp(ts);
                    ci->str_extra = strdup(conv);
                    ci->args = malloc(sizeof(IROperand));
                    ci->args[0] = irop_temp(ta);
                    ci->arg_count = 1;
                    ta = ts;
                }
                if (acc < 0) { acc = ta; continue; }
                int tc = alloc_temp(s);
                IRInstr *cc = ir_emit(s->mod, IR_CALL);
                cc->dest = irop_temp(tc);
                cc->str_extra = strdup("hylian_str_concat");
                cc->args = malloc(2 * sizeof(IROperand));
                cc->args[0] = irop_temp(acc);
                cc->args[1] = irop_temp(ta);
                cc->arg_count = 2;
                acc = tc;
            }
            if (acc < 0) {
                acc = alloc_temp(s);
                IRInstr *e = ir_emit(s->mod, IR_CONST_STR);
                e->dest = irop_temp(acc);
                e->src1 = irop_const_str(strdup(""));
            }
            return acc;
        }

        /* ── helper(x) inside a method meaning self.helper(x) ─────────── */
        if (call->implicit_self && s->class_name) {
            IdentifierNode self_id = {0};
            self_id.base.type = NODE_IDENTIFIER;
            self_id.base.resolved_type = make_simple_type((char *)s->class_name, 0);
            self_id.name = "self";
            MethodCallNode mc = {0};
            mc.base.type = NODE_METHOD_CALL;
            mc.base.resolved_type = call->base.resolved_type;
            mc.object = (ASTNode *)&self_id;
            mc.method = call->name;
            mc.args = call->args;
            mc.arg_count = call->arg_count;
            return lower_expr((ASTNode *)&mc, s);
        }

        /* ── Indirect call: fp(args) through a variable ───────────────── */
        if (call->is_indirect) {
            IdentifierNode fp_id = {0};
            fp_id.base.type = NODE_IDENTIFIER;
            fp_id.name = call->name;
            int tf = lower_expr((ASTNode *)&fp_id, s);
            return lower_indirect_call(tf, call->args, call->arg_count, call->callee_type, s);
        }

        /* ── General function call ─────────────────────────────────────── */
        {
            int t = alloc_temp(s);
            int nargs = call->arg_count;
            /* If we're inside a module and the callee is a sibling function,
               mangle it to ModuleName__funcname so it resolves correctly. */
            const char *resolved_name = call->name;
            char mangled_sibling[256];
            if (s->current_module) {
                for (int _mi = 0; _mi < s->module_func_count; _mi++) {
                    if (s->module_func_names[_mi] &&
                        strcmp(s->module_func_names[_mi], call->name) == 0) {
                        snprintf(mangled_sibling, sizeof(mangled_sibling),
                                 "%s__%s", s->current_module, call->name);
                        resolved_name = mangled_sibling;
                        break;
                    }
                }
            }
            int use_c_abi_args = tc_func_is_external_decl(resolved_name);
            /* Default parameter values: `int f(int a, int b = 5)` called as
               f(1) gets the callee's default for each missing trailing
               argument. The default expression is lowered here, at the call
               site, so it should be a literal or constant. */
            ASTNode **call_args = call->args;
            FuncNode *callee = lower_find_func(call->name);
            if (callee && nargs < callee->param_count) {
                int total = callee->param_count;
                ASTNode **ext = malloc(total * sizeof(ASTNode *));
                for (int i = 0; i < nargs; i++) ext[i] = call->args[i];
                int filled = nargs;
                while (filled < total) {
                    VarDeclNode *p = (VarDeclNode *)callee->params[filled];
                    if (!p || !p->initializer) break;
                    ext[filled++] = p->initializer;
                }
                call_args = ext;
                nargs = filled;
            }
            IROperand *arg_ops = NULL;
            int *arg_aggr = NULL;
            if (nargs > 0) {
                arg_ops = malloc(nargs * sizeof(IROperand));
                for (int i = 0; i < nargs; i++) {
                    /* A struct passed BY VALUE to C follows the SysV
                       classification (registers per eightbyte, or the stack
                       for big ones), so hand over its address plus a
                       descriptor and let the backend do the loading. */
                    if (use_c_abi_args && lower_is_value_struct(s, &call_args[i]->resolved_type)) {
                        int desc = ast_sysv_aggregate(s->mod->classes, s->mod->class_count,
                                                      call_args[i]->resolved_type.name);
                        if (desc) {
                            if (!arg_aggr) arg_aggr = calloc(nargs, sizeof(int));
                            arg_aggr[i] = desc;
                            arg_ops[i] = irop_temp(lower_object_base_ptr(call_args[i], s));
                            continue;
                        }
                        CLeaf lv[64]; int csize = 0;
                        int nl = ast_c_layout(s->mod->classes, s->mod->class_count,
                                              call_args[i]->resolved_type.name, lv, 64, &csize, &desc);
                        if (nl > 0) {
                            const char *img = lower_image_class(s, csize);
                            char nm[64];
                            snprintf(nm, sizeof nm, "__cimg_arg_%d", alloc_label(s));
                            emit_alloca(s, nm, img, TYPE_SIMPLE);
                            int tb = alloc_temp(s);
                            IRInstr *af = ir_emit(s->mod, IR_ADDROF);
                            af->dest = irop_temp(tb); af->str_extra = strdup(nm);
                            lower_marshal(s, lower_object_base_ptr(call_args[i], s), tb, lv, nl, 1);
                            if (!arg_aggr) arg_aggr = calloc(nargs, sizeof(int));
                            arg_aggr[i] = desc;
                            arg_ops[i] = irop_temp(tb);
                            continue;
                        }
                        fprintf(stderr, "[lower] struct '%s' can't be passed by value to C "
                                        "(nested struct, array, union or padded layout)\n",
                                call_args[i]->resolved_type.name);
                    }
                    int ta = use_c_abi_args
                           ? lower_c_call_arg(call_args[i], s)
                           : lower_call_arg(call_args[i], s);
                    /* C wants a bare code address: unwrap a closure value held in a variable */
                    if (use_c_abi_args && call_args[i]->resolved_type.is_fn &&
                        call_args[i]->type != NODE_LAMBDA &&
                        !(call_args[i]->type == NODE_FUNC_CALL &&
                          !strcmp(((FuncCallNode *)call_args[i])->name, "__addrof_fn__")))
                        ta = lower_closure_code(s, ta, NULL);
                    /* Convert the argument to the declared parameter type when
                       one side is a float: `sqrt(2)` passes 2.0, a `double`
                       given to a `float32` parameter is narrowed, and a float
                       given to an int parameter is truncated - the same
                       implicit conversions C does at a call. (This matters for
                       correctness now, not just convenience: float parameters
                       travel in xmm registers, so an int value arriving where
                       a float is expected would be read from the wrong place.) */
                    int pk = tc_func_param_kind(call->name, i);
                    const char *an = call_args[i]->resolved_type.kind == TYPE_SIMPLE
                                         ? call_args[i]->resolved_type.name : NULL;
                    int ak = 0; /* 0 unknown, 1 int-like, 2 float64, 4 float32 */
                    if (an) {
                        if (!strcmp(an, "float") || !strcmp(an, "double") || !strcmp(an, "float64")) ak = 2;
                        else if (!strcmp(an, "float32")) ak = 4;
                        else if (strcmp(an, "unknown") && strcmp(an, "auto") && strcmp(an, "str") &&
                                 strcmp(an, "void") && strcmp(an, "Error")) ak = 1;
                    }
                    if (call_args[i]->type == NODE_LITERAL && ((LiteralNode *)call_args[i])->lit_type == LIT_FLOAT) ak = 2;
                    const char *conv = NULL;
                    /* C promotes a float passed through `...` to double */
                    if (callee && callee->is_variadic && i >= callee->param_count && ak == 4) conv = "float";
                    else if (pk == 2 && ak != 2 && ak != 0) conv = "float";
                    else if (pk == 4 && ak != 4 && ak != 0) conv = "float32";
                    else if (pk == 1 && (ak == 2 || ak == 4)) conv = "int";
                    if (conv) {
                        int tc = alloc_temp(s);
                        IRInstr *c = ir_emit(s->mod, IR_CAST);
                        c->dest = irop_temp(tc); c->src1 = irop_temp(ta); c->str_extra = strdup(conv);
                        ta = tc;
                    }
                    arg_ops[i] = irop_temp(ta);
                }
            }
            /* A Hylian function returning a struct by value gets a hidden first
               argument: the address of a buffer here in the caller's frame, which
               is also the call's value. */
            int sret_t = -1;
            if (!use_c_abi_args && callee && callee->body_count > 0 &&
                lower_is_value_struct(s, &callee->return_type)) {
                char nm[64];
                snprintf(nm, sizeof(nm), "__sret_%d", alloc_label(s));
                emit_alloca(s, nm, callee->return_type.name, TYPE_SIMPLE);
                sret_t = alloc_temp(s);
                IRInstr *af = ir_emit(s->mod, IR_ADDROF);
                af->dest = irop_temp(sret_t);
                af->str_extra = strdup(nm);
                IROperand *na = malloc((nargs + 1) * sizeof(IROperand));
                na[0] = irop_temp(sret_t);
                for (int i = 0; i < nargs; i++) na[i + 1] = arg_ops ? arg_ops[i] : na[0];
                free(arg_ops);
                arg_ops = na;
                nargs++;
                t = sret_t;      /* the call's value is the buffer's address */
            }
            /* A C function returning a struct by value: the backend writes it
               into a hidden local and the call's value is that local's
               ADDRESS - the same representation every other struct
               expression has. The local must exist before the call. */
            int ret_desc = 0;
            char *ret_buf = NULL;
            CLeaf ret_lv[64]; int ret_nl = 0;   /* >0: copy the C-layout result into a Hylian struct */
            if (use_c_abi_args && lower_is_value_struct(s, &call->base.resolved_type)) {
                ret_desc = ast_sysv_aggregate(s->mod->classes, s->mod->class_count,
                                              call->base.resolved_type.name);
                const char *ret_type = call->base.resolved_type.name;
                if (!ret_desc) {
                    int csize = 0;
                    ret_nl = ast_c_layout(s->mod->classes, s->mod->class_count, ret_type,
                                          ret_lv, 64, &csize, &ret_desc);
                    if (ret_nl > 0) ret_type = lower_image_class(s, csize);
                    else ret_desc = 0;
                }
                if (ret_desc) {
                    char buf_name[64];
                    snprintf(buf_name, sizeof(buf_name), "__ret_%d", alloc_label(s));
                    ret_buf = strdup(buf_name);
                    emit_alloca(s, ret_buf, ret_type, TYPE_SIMPLE);
                }
            }
            IRInstr *ins = ir_emit(s->mod, IR_CALL);
            ins->dest      = irop_temp(t);
            ins->str_extra = strdup(resolved_name);
            ins->args      = arg_ops;
            ins->arg_count = nargs;
            ins->arg_aggr  = arg_aggr;
            ins->extra_int = tc_func_return_flags(resolved_name);
            ins->ret_aggr  = ret_desc;
            ins->str_extra2 = ret_buf;
            if (ret_nl > 0) {
                /* the call left C-layout bytes at t; hand back a Hylian-layout copy */
                char hn[64];
                snprintf(hn, sizeof hn, "__hret_%d", alloc_label(s));
                emit_alloca(s, hn, call->base.resolved_type.name, TYPE_SIMPLE);
                int th = alloc_temp(s);
                IRInstr *af = ir_emit(s->mod, IR_ADDROF);
                af->dest = irop_temp(th); af->str_extra = strdup(hn);
                lower_marshal(s, th, t, ret_lv, ret_nl, 0);
                return th;
            }
            return t;
        }
    }

    case NODE_METHOD_CALL: {
        MethodCallNode *mc = (MethodCallNode *)node;
        if (mc->field_fn_type) {
            /* obj.handler(args): load the pointer out of the field, call through it */
            MemberAccessNode fa = {0};
            fa.base.type = NODE_MEMBER_ACCESS;
            fa.base.resolved_type = *mc->field_fn_type;
            fa.object = mc->object;
            fa.member = mc->method;
            int tf = lower_expr((ASTNode *)&fa, s);
            return lower_indirect_call(tf, mc->args, mc->arg_count, mc->field_fn_type, s);
        }
        int t = alloc_temp(s);

        /* Array intrinsics */
        int is_arr = (mc->object &&
                      mc->object->resolved_type.kind == TYPE_ARRAY);
        if (is_arr && strcmp(mc->method, "push") == 0 && mc->arg_count >= 1) {
            char *arr_name = (mc->object->type == NODE_IDENTIFIER)
                             ? strdup(((IdentifierNode *)mc->object)->name) : NULL;
            int tobj = lower_expr(mc->object, s);
            int tval = lower_stored_value(mc->args[0], s);
            IRInstr *ins = ir_emit(s->mod, IR_ARRAY_PUSH);
            ins->dest      = irop_temp(t);
            ins->src1      = irop_temp(tobj);
            ins->src2      = irop_temp(tval);
            ins->str_extra = arr_name;
            return t;
        }
        if (is_arr && strcmp(mc->method, "pop") == 0) {
            int tobj = lower_expr(mc->object, s);
            IRInstr *ins = ir_emit(s->mod, IR_ARRAY_POP);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tobj);
            { const char *fl = lower_array_elem_float(&mc->object->resolved_type); if (fl) ins->str_extra2 = strdup(fl); }
            return t;
        }
        /* array.len()/array.cap() as a method call — typecheck.c already
           accepts these (mirroring the `arr.len` field-access form below),
           but codegen had no case for them, so they fell into the generic
           IR_CALL path and tried to call a function literally named "len"
           that doesn't exist. Route to the same array intrinsics as the
           field-access form. */
        if (is_arr && (strcmp(mc->method, "len") == 0 || strcmp(mc->method, "cap") == 0)) {
            IROpcode irop = strcmp(mc->method, "cap") == 0 ? IR_ARRAY_CAP : IR_ARRAY_LEN;
            int tobj = lower_expr(mc->object, s);
            IRInstr *ins = ir_emit(s->mod, irop);
            ins->dest = irop_temp(t);
            ins->src1 = irop_temp(tobj);
            return t;
        }

        /* Generic method call — evaluate self and args before emitting IR_CALL */
        {
            /* Check if the object is a known module name — if so, emit a direct call
               to the mangled name ModuleName__method without passing self. */
            if (mc->object && mc->object->type == NODE_IDENTIFIER) {
                const char *obj_name = ((IdentifierNode *)mc->object)->name;
                if (lower_is_module(obj_name)) {
                    int t2 = alloc_temp(s);
                    int nargs2 = mc->arg_count;
                    IROperand *arg_ops2 = NULL;
                    if (nargs2 > 0) {
                        arg_ops2 = malloc(nargs2 * sizeof(IROperand));
                        for (int i = 0; i < nargs2; i++)
                            arg_ops2[i] = irop_temp(lower_call_arg(mc->args[i], s));
                    }
                    size_t msz = strlen(obj_name) + 2 + strlen(mc->method) + 1;
                    char *mname2 = malloc(msz);
                    snprintf(mname2, msz, "%s__%s", obj_name, mc->method);
                    IRInstr *ins2 = ir_emit(s->mod, IR_CALL);
                    ins2->dest      = irop_temp(t2);
                    ins2->str_extra = mname2;
                    ins2->args      = arg_ops2;
                    ins2->arg_count = nargs2;
                    ins2->extra_int = tc_func_return_flags(mname2);
                    return t2;
                }
            }

            char *mname;
            if (mc->is_ufcs) {
                /* UFCS: typecheck already verified a free function named
                   exactly `mc->method` exists with the right arity — call
                   it directly rather than mangling to ClassName_method. */
                mname = strdup(mc->method);
            } else {
                const char *cname = NULL;
                if (mc->object && mc->object->resolved_type.kind == TYPE_SIMPLE &&
                    mc->object->resolved_type.name)
                    cname = mc->object->resolved_type.name;
                if (cname) {
                    size_t sz = strlen(cname) + 1 + strlen(mc->method) + 1;
                    mname = malloc(sz);
                    snprintf(mname, sz, "%s_%s", cname, mc->method);
                } else {
                    mname = strdup(mc->method);
                }
            }
            int total = 1 + mc->arg_count;
            IROperand *arg_ops = malloc(total * sizeof(IROperand));
            /* `self` must be the object's ADDRESS. lower_expr() on a by-value
               struct variable loads its first 8 bytes instead, so a method on a
               struct received garbage as its receiver — the same address-vs-value
               distinction that field access gets from lower_object_base_ptr, so
               use exactly that. Heap classes still resolve to the stored
               pointer, as before. */
            arg_ops[0] = irop_temp(lower_object_base_ptr(mc->object, s));
            for (int i = 0; i < total - 1; i++)
                arg_ops[i + 1] = irop_temp(lower_call_arg(mc->args[i], s));
            IRInstr *ins = ir_emit(s->mod, IR_CALL);
            ins->dest      = irop_temp(t);
            ins->str_extra = mname;
            ins->args      = arg_ops;
            ins->arg_count = total;
            /* The method's symbol is Class_method but the typechecker registers
               Class__method, so the name lookup finds nothing for a real method:
               fall back to the result type the typechecker gave this call. Without
               it a float-returning method's result was read from rax, not xmm0. */
            ins->extra_int = tc_func_return_flags(mname);
            if (!ins->extra_int) ins->extra_int = tc_type_return_flags(&mc->base.resolved_type);
            return t;
        }
    }

    case NODE_MEMBER_ACCESS: {
        MemberAccessNode *ma = (MemberAccessNode *)node;
        int t = alloc_temp(s);

        /* array.len / array.cap */
        if (ma->object && ma->object->resolved_type.kind == TYPE_ARRAY &&
            ma->object->resolved_type.fixed_size > 0 &&
            (ma->object->type == NODE_MEMBER_ACCESS || (ma->object->type == NODE_IDENTIFIER &&
             lower_is_self_field(s, ((IdentifierNode *)ma->object)->name)))) {
            IRInstr *ins = ir_emit(s->mod, IR_CONST_INT);
            ins->dest = irop_temp(t); ins->src1 = irop_const_int(ma->object->resolved_type.fixed_size);
            return t;
        }
        {
            int addr = lower_fixed_field(node, s, NULL);
            if (addr >= 0) return addr;
        }
        if (ma->object && ma->object->resolved_type.kind == TYPE_ARRAY) {
            IROpcode irop = strcmp(ma->member, "cap") == 0 ? IR_ARRAY_CAP : IR_ARRAY_LEN;
            int tobj = lower_expr(ma->object, s);
            IRInstr *ins = ir_emit(s->mod, irop);
            ins->dest = irop_temp(t); ins->src1 = irop_temp(tobj);
            return t;
        }

        /* multi.tag / multi.value */
        if (ma->object && ma->object->resolved_type.kind == TYPE_MULTI) {
            IROpcode irop = strcmp(ma->member, "value") == 0 ? IR_MULTI_VALUE : IR_MULTI_TAG;
            int tobj = lower_expr(ma->object, s);
            IRInstr *ins = ir_emit(s->mod, irop);
            ins->dest = irop_temp(t); ins->src1 = irop_temp(tobj);
            return t;
        }

        /* Class field access — must come before enum check because a class
           instance variable is also a NODE_IDENTIFIER.

           Three cases:
             - heap object (created with `new`, has_ctor == 1): the local
               variable holds the malloc'd pointer directly — use IR_LOAD_VAR.
             - stack struct identifier (declared bare, no `new`): the local IS
               the struct data — use IR_ADDROF to get its address.
             - chained stack struct access (ev.key.keysym): walk the whole chain
               with lower_stack_struct_addrof to get the root address + cumulative
               byte offset, then adjust the base pointer before emitting
               IR_GET_FIELD.  This avoids treating intermediate field values as
               pointers, which caused the SIGSEGV. */
        if (ma->object && ma->object->resolved_type.kind == TYPE_SIMPLE &&
                    ma->object->resolved_type.name) {
                    int tobj = lower_object_base_ptr(ma->object, s);
                    IRInstr *ins    = ir_emit(s->mod, IR_GET_FIELD);
                    ins->dest       = irop_temp(t);
                    ins->src1       = irop_temp(tobj);
                    ins->str_extra  = strdup(ma->object->resolved_type.name);
                    ins->str_extra2 = strdup(ma->member);
                    return t;
                }

        /* Module.CONST — resolve to the mangled static/const name */
        if (ma->object && ma->object->type == NODE_IDENTIFIER) {
            IdentifierNode *id = (IdentifierNode *)ma->object;
            if (lower_is_module(id->name)) {
                /* Emit IR_LOAD_VAR for ModuleName__member */
                char mangled[256];
                snprintf(mangled, sizeof(mangled), "%s__%s", id->name, ma->member);
                IRInstr *ins  = ir_emit(s->mod, IR_LOAD_VAR);
                ins->dest     = irop_temp(t);
                ins->str_extra = strdup(mangled);
                return t;
            }
            /* EnumName.Variant — resolve to its integer value right here.
               This used to emit IR_ENUM_VAL, which lowered to taking the
               ADDRESS of a symbol named `Enum_Variant` that nothing anywhere
               ever defined, so any program mentioning an enum value failed to
               link with "undefined reference to Status_Ok". A variant is a
               compile-time integer constant; emitting it as one also lets
               constant folding and branch folding see through it. */
            int found = 0;
            long enum_val = 0;
            for (int ei = 0; ei < s->mod->enum_count && !found; ei++) {
                EnumNode *en = s->mod->enums[ei];
                if (!en || !en->name || strcmp(en->name, id->name) != 0) continue;
                for (int vi = 0; vi < en->variant_count; vi++) {
                    if (en->variants[vi].name &&
                        strcmp(en->variants[vi].name, ma->member) == 0) {
                        enum_val = en->variants[vi].value;
                        found = 1;
                        break;
                    }
                }
            }
            if (!found) {
                fprintf(stderr,
                        "hylian: unknown enum value '%s.%s' — emitting 0\n",
                        id->name, ma->member);
            }
            IRInstr *ins = ir_emit(s->mod, IR_CONST_INT);
            ins->dest    = irop_temp(t);
            ins->src1    = irop_const_int(enum_val);
            return t;
        }

        /* Fallback: load as var */
        IRInstr *ins  = ir_emit(s->mod, IR_LOAD_VAR);
        ins->dest     = irop_temp(t);
        ins->str_extra = strdup(ma->member);
        return t;
    }

    case NODE_NEW: {
        NewNode *nn = (NewNode *)node;
        int t = alloc_temp(s);
        int nargs = nn->arg_count > 5 ? 5 : nn->arg_count;
        IROperand *arg_ops = NULL;
        if (nargs > 0) {
            arg_ops = malloc(nargs * sizeof(IROperand));
            for (int i = 0; i < nargs; i++)
                arg_ops[i] = irop_temp(lower_expr(nn->args[i], s));
        }

        if (s->in_unsafe) {
            /* Inside unsafe block — emit a plain malloc call, programmer manages memory */
            IRInstr *ins = ir_emit(s->mod, IR_NEW);
            ins->dest      = irop_temp(t);
            ins->str_extra = strdup(nn->class_name);
            ins->extra_int = 1; /* flag: malloc path (unsafe) */
            ins->args      = arg_ops;
            ins->arg_count = nargs;
        } else {
            /* Normal path — allocate from the function's implicit arena */
            /* Normal path: the collected heap (see ir_to_mir.c), so the object may escape */
            IRInstr *ins   = ir_emit(s->mod, IR_ARENA_ALLOC);
            ins->dest      = irop_temp(t);
            ins->str_extra = strdup(nn->class_name);
            ins->args      = arg_ops;
            ins->arg_count = nargs;
        }
        return t;
    }

    case NODE_ARRAY_LITERAL: {
        ArrayLiteralNode *al = (ArrayLiteralNode *)node;
        int t = alloc_temp(s);
        IROperand *elem_ops = NULL;
        if (al->elem_count > 0) {
            elem_ops = malloc(al->elem_count * sizeof(IROperand));
            for (int i = 0; i < al->elem_count; i++)
                elem_ops[i] = irop_temp(lower_stored_value(al->elements[i], s));
        }
        IRInstr *ins = ir_emit(s->mod, IR_ARRAY_INIT);
        ins->dest      = irop_temp(t);
        ins->args      = elem_ops;
        ins->arg_count = al->elem_count;
        return t;
    }

    case NODE_INDEX: {
        IndexNode *ix = (IndexNode *)node;
        /* s[i] on a str: the byte at offset i (0-255), no bounds check */
        if (ix->object->resolved_type.kind == TYPE_SIMPLE && ix->object->resolved_type.name &&
            strcmp(ix->object->resolved_type.name, "str") == 0) {
            int tstr = lower_expr(ix->object, s);
            int tidx = lower_expr(ix->index, s);
            int taddr = alloc_temp(s);
            IRInstr *add = ir_emit(s->mod, IR_ADD);
            add->dest = irop_temp(taddr); add->src1 = irop_temp(tstr); add->src2 = irop_temp(tidx);
            int tb = alloc_temp(s);
            IRInstr *ld = ir_emit(s->mod, IR_LOAD_PTR);
            ld->dest = irop_temp(tb); ld->src1 = irop_temp(taddr);
            ld->str_extra = strdup("uint8");
            return tb;
        }
        int tobj;
        int is_flat = 0;
        const char *flat_elem_type = NULL;
        /* Detect static array access — use IR_ADDROF instead of IR_LOAD_VAR
         * so we get the address of the flat .data block, not its first value. */
        int fixed = lower_fixed_field(ix->object, s, &flat_elem_type);
        if (fixed >= 0) {
            tobj = fixed;
            is_flat = 1;
        } else if (ix->object->type == NODE_IDENTIFIER) {
            const char *oname = ((IdentifierNode *)ix->object)->name;
            const LocalStaticAlias *lsa = lower_find_local_static(s, oname);
            if (lsa && lsa->array_size > 0) {
                /* Local-function static array: ADDROF the mangled label */
                is_flat = 1;
                tobj = alloc_temp(s);
                IRInstr *af   = ir_emit(s->mod, IR_ADDROF);
                af->dest      = irop_temp(tobj);
                af->str_extra = strdup(lsa->mangled_name);
                /* Find elem type */
                for (int _i = 0; _i < s->static_var_count; _i++) {
                    if (s->static_vars[_i].name &&
                        strcmp(s->static_vars[_i].name, lsa->mangled_name) == 0) {
                        flat_elem_type = s->static_vars[_i].type_name;
                        break;
                    }
                }
            } else {
                const char *top_type = lower_find_top_static_array_type(s, oname);
                if (top_type) {
                    /* Top-level / module static array: ADDROF the global label */
                    is_flat = 1;
                    flat_elem_type = top_type;
                    tobj = alloc_temp(s);
                    IRInstr *af   = ir_emit(s->mod, IR_ADDROF);
                    af->dest      = irop_temp(tobj);
                    af->str_extra = strdup(oname);
                } else {
                    tobj = lower_expr(ix->object, s);
                }
            }
        } else {
            tobj = lower_expr(ix->object, s);
        }
        int tidx = lower_expr(ix->index, s);
        int t    = alloc_temp(s);
        IRInstr *ins = ir_emit(s->mod, IR_ARRAY_LOAD);
        ins->dest = irop_temp(t);
        ins->src1 = irop_temp(tobj);
        ins->src2 = irop_temp(tidx);
        if (!is_flat) {
            const char *fl = lower_array_elem_float(&ix->object->resolved_type);
            if (!fl) fl = lower_float_type_name(&node->resolved_type);
            if (fl) ins->str_extra2 = strdup(fl);
        }
        if (is_flat) {
            ins->extra_int = 1;
            ins->str_extra = flat_elem_type ? strdup(flat_elem_type) : NULL;
        }
        return t;
    }

    case NODE_INTERP_STRING: {
        InterpStringNode *istr = (InterpStringNode *)node;
        int t = alloc_temp(s);
        IRInstr *ins = ir_emit(s->mod, IR_INTERP_STR);
        ins->dest          = irop_temp(t);
        ins->extra_segs    = istr->segments;
        ins->extra_seg_count = istr->seg_count;
        return t;
    }

    case NODE_TUPLE: {
        TupleNode *tn = (TupleNode *)node;
        return lower_expr(tn->lowered, s);
    }

    case NODE_TRY: {
        TryNode *tr = (TryNode *)node;
        /* Evaluate the call, test its error, and either return that error from
           this function (running defers like any other return) or carry on
           with the value. */
        int tval = lower_expr(tr->operand, s);
        int terr;
        if (tr->mode == 1) {
            terr = alloc_temp(s);
            char fname[16];
            snprintf(fname, sizeof fname, "_%d", tr->operand_count - 1);
            IRInstr *gf = ir_emit(s->mod, IR_GET_FIELD);
            gf->dest = irop_temp(terr);
            gf->src1 = irop_temp(tval);
            gf->str_extra = strdup(tr->operand_class);
            gf->str_extra2 = strdup(fname);
        } else {
            terr = tval;
        }
        int lbl_ok = alloc_label(s);
        { IRInstr *j = ir_emit(s->mod, IR_JUMP_UNLESS); j->src1 = irop_temp(terr); j->src2 = irop_label(lbl_ok); }
        {
            /* return <the error> in the shape this function returns */
            TempRefNode eref = {0};
            eref.base.type = NODE_TEMP_REF;
            eref.base.resolved_type = make_simple_type("Error", 1);
            eref.temp = terr;
            ReturnNode ret = {0};
            ret.base.type = NODE_RETURN;
            if (tr->ret_class) {
                StructLiteralNode sl = {0};
                sl.base.type = NODE_STRUCT_LITERAL;
                sl.class_name = tr->ret_class;
                sl.field_count = tr->ret_count;
                char *names[16]; char nbuf[16][8];
                ASTNode *vals[16];
                LiteralNode zeros[16];
                for (int i = 0; i < tr->ret_count && i < 16; i++) {
                    snprintf(nbuf[i], sizeof nbuf[i], "_%d", i);
                    names[i] = nbuf[i];
                    if (i == tr->ret_count - 1) {
                        vals[i] = (ASTNode *)&eref;
                    } else {
                        memset(&zeros[i], 0, sizeof zeros[i]);
                        zeros[i].base.type = NODE_LITERAL;
                        zeros[i].base.resolved_type = make_simple_type("int", 0);
                        zeros[i].value = "0";
                        zeros[i].lit_type = LIT_INT;
                        vals[i] = (ASTNode *)&zeros[i];
                    }
                }
                sl.field_names = names;
                sl.field_values = vals;
                sl.base.resolved_type = make_simple_type(tr->ret_class, 0);
                ret.value = (ASTNode *)&sl;
                lower_stmt((ASTNode *)&ret, s);
            } else {
                ret.value = (ASTNode *)&eref;
                lower_stmt((ASTNode *)&ret, s);
            }
        }
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_ok); }
        if (tr->mode == 1 && tr->result_class) {
            /* 3+ elements: copy all but the error into a tuple of their own */
            int n = tr->operand_count - 1;
            TempRefNode refs[16];
            char nbuf[16][8]; char *names[16]; ASTNode *vals[16];
            for (int i = 0; i < n && i < 16; i++) {
                int tv = alloc_temp(s);
                snprintf(nbuf[i], sizeof nbuf[i], "_%d", i);
                IRInstr *gf = ir_emit(s->mod, IR_GET_FIELD);
                gf->dest = irop_temp(tv);
                gf->src1 = irop_temp(tval);
                gf->str_extra = strdup(tr->operand_class);
                gf->str_extra2 = strdup(nbuf[i]);
                memset(&refs[i], 0, sizeof refs[i]);
                refs[i].base.type = NODE_TEMP_REF;
                refs[i].temp = tv;
                names[i] = nbuf[i];
                vals[i] = (ASTNode *)&refs[i];
            }
            StructLiteralNode sl = {0};
            sl.base.type = NODE_STRUCT_LITERAL;
            sl.class_name = tr->result_class;
            sl.field_count = n;
            sl.field_names = names;
            sl.field_values = vals;
            sl.base.resolved_type = make_simple_type(tr->result_class, 0);
            return lower_expr((ASTNode *)&sl, s);
        }
        if (tr->mode == 1) {
            int tv = alloc_temp(s);
            IRInstr *gf = ir_emit(s->mod, IR_GET_FIELD);
            gf->dest = irop_temp(tv);
            gf->src1 = irop_temp(tval);
            gf->str_extra = strdup(tr->operand_class);
            gf->str_extra2 = strdup("_0");
            return tv;
        }
        int tz = alloc_temp(s);
        IRInstr *z = ir_emit(s->mod, IR_CONST_INT);
        z->dest = irop_temp(tz);
        z->src1 = irop_const_int(0);
        return tz;
    }

    case NODE_STRUCT_LITERAL: {
        StructLiteralNode *sl = (StructLiteralNode *)node;
        /* Allocate a hidden named stack slot for the struct */
        int uid = alloc_label(s);
        char hidden_name[64];
        snprintf(hidden_name, sizeof(hidden_name), "__struct_%d", uid);
        emit_alloca(s, hidden_name, sl->class_name, TYPE_SIMPLE);
        /* Get address of the stack slot */
        int taddr = alloc_temp(s);
        {
            IRInstr *af   = ir_emit(s->mod, IR_ADDROF);
            af->dest      = irop_temp(taddr);
            af->str_extra = strdup(hidden_name);
        }
        /* Initialize each named field */
        for (int i = 0; i < sl->field_count; i++) {
            ASTNode *fv = sl->field_values[i];
            if (lower_is_value_struct(s, &fv->resolved_type)) {
                /* nested struct field: copy the whole value in, not its address */
                int width = 0; const char *ftype = NULL;
                int off = ast_field_offset(s->mod->classes, s->mod->class_count,
                                           sl->class_name, sl->field_names[i], &width, &ftype);
                if (off >= 0) {
                    int size = ast_class_byte_size(s->mod->classes, s->mod->class_count, fv->resolved_type.name);
                    int tsrc = lower_struct_value_addr(fv, s);
                    int tdst = taddr;
                    if (off > 0) {
                        tdst = alloc_temp(s);
                        IRInstr *add = ir_emit(s->mod, IR_ADD);
                        add->dest = irop_temp(tdst);
                        add->src1 = irop_temp(taddr);
                        add->src2 = irop_const_int((long)off);
                    }
                    lower_emit_memcpy(s, tdst, tsrc, size);
                    continue;
                }
            }
            int tval = lower_expr(fv, s);
            IRInstr *sf    = ir_emit(s->mod, IR_SET_FIELD);
            sf->src1       = irop_temp(taddr);
            sf->src2       = irop_temp(tval);
            sf->str_extra  = strdup(sl->class_name);
            sf->str_extra2 = strdup(sl->field_names[i]);
        }
        return taddr;  /* caller gets a pointer to the stack struct */
    }

    default: {
        int t = alloc_temp(s);
        IRInstr *ins = ir_emit(s->mod, IR_CONST_INT);
        ins->dest = irop_temp(t);
        ins->src1 = irop_const_int(0);
        return t;
    }
    } /* switch */
}


static void lower_stmts(ASTNode **stmts, int count, LowerState *s) {
    for (int i = 0; i < count; i++)
        lower_stmt(stmts[i], s);
}

/* `v` (NULL for none) as a value of the multi type `mt`: a new tagged union,
   unless it already is one. */
static int lower_multi_box(const Type *mt, ASTNode *v, LowerState *s) {
    if (v && v->resolved_type.kind == TYPE_MULTI) return lower_expr(v, s);
    int tag = 0, tval = -1;
    if (v) {
        tval = lower_expr(v, s);
        for (int i = 0; i < mt->elem_type_count; i++) {
            const Type *et = &mt->elem_types[i];
            if (et->name && v->resolved_type.name && !strcmp(et->name, v->resolved_type.name)) { tag = i; break; }
        }
    }
    int t = alloc_temp(s);
    IRInstr *ma = ir_emit(s->mod, IR_MULTI_ALLOC);
    ma->dest = irop_temp(t);
    ma->src1 = irop_const_int(tag);
    ma->src2 = tval >= 0 ? irop_temp(tval) : irop_const_int(0);
    return t;
}

static void lower_stmt(ASTNode *node, LowerState *s) {
    {
        int unused;
        if (lower_hoist_compound(node, s, &unused, 1)) return;
    }
    if (!node) return;

    switch (node->type) {

    case NODE_DEFER: {
        /* reaching the statement arms the defer; the code itself runs at exit */
        DeferNode *d = (DeferNode *)node;
        IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR);
        sv->str_extra = strdup(d->flag);
        sv->src1 = irop_const_bool(1);
        break;
    }

    case NODE_UNSAFE: {
        UnsafeBlockNode *ub = (UnsafeBlockNode *)node;
        int prev = s->in_unsafe;
        s->in_unsafe = 1;
        lower_stmts(ub->body, ub->body_count, s);
        s->in_unsafe = prev;
        break;
    }

    case NODE_VAR_DECL: {
        VarDeclNode *vd = (VarDeclNode *)node;
        if (vd->initializer && vd->initializer->type == NODE_LAMBDA && !lower_closure_escapes(s, vd->var_name))
            ((LambdaNode *)vd->initializer)->heap = 0;
        /* Choose a type_name string that codegen can use for dispatch */
        const char *tname =
            vd->var_type.kind == TYPE_SIMPLE ? vd->var_type.name :
            vd->var_type.kind == TYPE_ARRAY  ? "array" :
            vd->var_type.kind == TYPE_MULTI  ? "multi" : NULL;
        emit_alloca(s, vd->var_name, tname, vd->var_type.kind);

        if (vd->var_type.kind == TYPE_MULTI) {
            int talloc = lower_multi_box(&vd->var_type, vd->initializer, s);
            IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR);
            sv->str_extra = strdup(vd->var_name);
            sv->src1      = irop_temp(talloc);
        } else if (vd->var_type.kind == TYPE_ARRAY && !vd->initializer) {
            /* No initializer for array: allocate an empty 8-slot array */
            int alloc_t = alloc_temp(s);
            IRInstr *alloc = ir_emit(s->mod, IR_ARRAY_ALLOC);
            alloc->dest = irop_temp(alloc_t);
            const char *et = (vd->var_type.elem_type_count > 0 && vd->var_type.elem_types[0].name)
                             ? vd->var_type.elem_types[0].name : "?";
            alloc->str_extra = strdup(et);
            IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR);
            sv->str_extra = strdup(vd->var_name);
            sv->src1      = irop_temp(alloc_t);
        } else if (vd->initializer && lower_is_value_struct(s, &vd->var_type) &&
                   vd->initializer->resolved_type.kind == TYPE_SIMPLE && vd->initializer->resolved_type.name &&
                   strcmp(vd->initializer->resolved_type.name, vd->var_type.name) == 0) {
            lower_struct_assign_var(s, vd->var_name, vd->initializer);
        } else if (vd->initializer) {
            int ti = lower_expr(vd->initializer, s);
            if (vd->initializer->type == NODE_FUNC_CALL &&
                lower_copy_struct_return(s, vd->var_name, ti))
                break;
            IRInstr *sv   = ir_emit(s->mod, IR_STORE_VAR);
            sv->str_extra = strdup(vd->var_name);
            sv->src1      = irop_temp(ti);
        } else {
            IRInstr *sv   = ir_emit(s->mod, IR_STORE_VAR);
            sv->str_extra = strdup(vd->var_name);
            sv->src1      = irop_const_int(0);
        }
        break;
    }

    case NODE_ASSIGN: {
        AssignNode *as = (AssignNode *)node;
        if (lower_is_value_struct(s, &as->value->resolved_type) && !lower_is_self_field(s, as->var_name) &&
            !lower_is_struct_param(s, as->var_name)) {
            lower_struct_assign_var(s, as->var_name, as->value);
            break;
        }
        /* typecheck stamps the target's type here when it is a multi */
        int tv = node->resolved_type.kind == TYPE_MULTI ? lower_multi_box(&node->resolved_type, as->value, s)
                                                        : lower_expr(as->value, s);
        if (as->value->type == NODE_FUNC_CALL && lower_copy_struct_return(s, as->var_name, tv))
            break;
        /* `x = v;` inside a method, where x is a field: this means `self.x = v`.
           Without it the store went to a GLOBAL named x — the write half of the
           same implicit-receiver gap that broke bare field reads. */
        if (lower_is_self_field(s, as->var_name)) {
            lower_store_self_field(s, as->var_name, tv);
            break;
        }
        /* Rewrite to mangled label if this is a function-local static */
        const LocalStaticAlias *_as_lsa = lower_find_local_static(s, as->var_name);
        const char *_as_name = _as_lsa ? _as_lsa->mangled_name : as->var_name;
        IRInstr *sv   = ir_emit(s->mod, IR_STORE_VAR);
        sv->str_extra = strdup(_as_name);
        sv->src1      = irop_temp(tv);
        break;
    }

    case NODE_COMPOUND_ASSIGN: {
        CompoundAssignNode *ca = (CompoundAssignNode *)node;
        if (ca->overload) { lower_stmt(ca->overload, s); break; }
        /* `x += n;` on an implicit field: load the field, combine, store back. */
        if (lower_is_self_field(s, ca->var_name)) {
            int tcur = lower_load_self_field(s, ca->var_name);
            int trhs = lower_expr(ca->value, s);
            int tres = alloc_temp(s);
            IROpcode cop = compound_assign_opcode(ca->op);
            IRInstr *op_ins = ir_emit(s->mod, cop);
            op_ins->dest = irop_temp(tres);
            op_ins->src1 = irop_temp(tcur);
            op_ins->src2 = irop_temp(trhs);
            lower_store_self_field(s, ca->var_name, tres);
            break;
        }
        /* Rewrite to mangled label if this is a function-local static */
        const LocalStaticAlias *_ca_lsa = lower_find_local_static(s, ca->var_name);
        const char *_ca_name = _ca_lsa ? _ca_lsa->mangled_name : ca->var_name;
        /* Load current value */
        int tcur = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tcur); lv->str_extra = strdup(_ca_name); }
        int trhs = lower_expr(ca->value, s);
        int tres = alloc_temp(s);
        if (strcmp(ca->op, "+=") == 0 && ca->value->resolved_type.kind == TYPE_SIMPLE &&
            ca->value->resolved_type.name && strcmp(ca->value->resolved_type.name, "str") == 0) {
            /* `s += "x"` on a string appends (a new string; strings are immutable) */
            IROperand *cargs = malloc(2 * sizeof(IROperand));
            cargs[0] = irop_temp(tcur); cargs[1] = irop_temp(trhs);
            IRInstr *cc = ir_emit(s->mod, IR_CALL);
            cc->dest = irop_temp(tres); cc->str_extra = strdup("hylian_str_concat");
            cc->args = cargs; cc->arg_count = 2;
            IRInstr *svs = ir_emit(s->mod, IR_STORE_VAR);
            svs->str_extra = strdup(_ca_name);
            svs->src1 = irop_temp(tres);
            break;
        }
        IROpcode irop = compound_assign_opcode(ca->op);
        IRInstr *op_ins = ir_emit(s->mod, irop);
        op_ins->dest = irop_temp(tres);
        op_ins->src1 = irop_temp(tcur);
        op_ins->src2 = irop_temp(trhs);
        IRInstr *sv   = ir_emit(s->mod, IR_STORE_VAR);
        sv->str_extra = strdup(_ca_name);
        sv->src1      = irop_temp(tres);
        break;
    }

    case NODE_MEMBER_ASSIGN: {
        MemberAssignNode *ma = (MemberAssignNode *)node;
        /* typecheck stamps the field's type here when it is a fixed array */
        if (node->resolved_type.kind == TYPE_ARRAY && node->resolved_type.fixed_size > 0) {
            MemberAccessNode *dst = calloc(1, sizeof *dst);
            dst->base.type = NODE_MEMBER_ACCESS;
            dst->base.resolved_type = node->resolved_type;
            dst->object = ma->object; dst->member = ma->member;
            const char *elem = NULL;
            int addr = lower_fixed_field((ASTNode *)dst, s, &elem);
            ArrayLiteralNode *al = (ArrayLiteralNode *)ma->value;
            for (int i = 0; addr >= 0 && i < node->resolved_type.fixed_size; i++) {
                int tv;
                if (i < al->elem_count) tv = lower_expr(al->elements[i], s);
                else {
                    tv = alloc_temp(s);
                    IRInstr *z = ir_emit(s->mod, IR_CONST_INT);
                    z->dest = irop_temp(tv); z->src1 = irop_const_int(0);
                }
                IRInstr *st = ir_emit(s->mod, IR_ARRAY_STORE);
                st->src1 = irop_temp(addr); st->src2 = irop_const_int(i); st->extra_src = irop_temp(tv);
                st->extra_int = 1; st->str_extra = elem ? strdup(elem) : NULL;
            }
            break;
        }
        if (lower_is_value_struct(s, &ma->value->resolved_type)) {
            /* `o.field = structValue;` - copy the whole nested struct into the field */
            const char *otype = (ma->object && ma->object->resolved_type.kind == TYPE_SIMPLE &&
                                 ma->object->resolved_type.name) ? ma->object->resolved_type.name : s->class_name;
            int width = 0; const char *ftype = NULL;
            int off = otype ? ast_field_offset(s->mod->classes, s->mod->class_count, otype, ma->member, &width, &ftype) : -1;
            if (off >= 0) {
                int size = ast_class_byte_size(s->mod->classes, s->mod->class_count, ma->value->resolved_type.name);
                int tsrc = lower_struct_value_addr(ma->value, s);
                int tobj = lower_object_base_ptr(ma->object, s);
                int tdst = tobj;
                if (off > 0) {
                    tdst = alloc_temp(s);
                    IRInstr *add = ir_emit(s->mod, IR_ADD);
                    add->dest = irop_temp(tdst);
                    add->src1 = irop_temp(tobj);
                    add->src2 = irop_const_int((long)off);
                }
                lower_emit_memcpy(s, tdst, tsrc, size);
                break;
            }
        }
        /* Evaluate value and object BEFORE emitting IR_SET_FIELD */
        int tval = lower_expr(ma->value, s);
        /* Same base-address rule as the read path — see lower_object_base_ptr.
           This used to unconditionally IR_ADDROF an identifier object, which
           made `self.field = x` write through a pointer to the self SLOT
           rather than to the object. */
        int tobj_or_self = lower_object_base_ptr(ma->object, s);
        char *obj_class;
        if (ma->object == NULL) {
            obj_class = s->class_name ? strdup(s->class_name) : strdup("?");
        } else {
            obj_class =
                (ma->object->resolved_type.kind == TYPE_SIMPLE && ma->object->resolved_type.name)
                ? strdup(ma->object->resolved_type.name)
                : (s->class_name ? strdup(s->class_name) : strdup("?"));
        }
        IRInstr *ins = ir_emit(s->mod, IR_SET_FIELD);
        ins->src1       = irop_temp(tobj_or_self);
        ins->src2       = irop_temp(tval);
        ins->str_extra  = obj_class;
        ins->str_extra2 = strdup(ma->member);
        break;
    }

    case NODE_INDEX_ASSIGN: {
        IndexAssignNode *ia = (IndexAssignNode *)node;
        /* s[i] = c on a str buffer: store one byte */
        if (ia->object->resolved_type.kind == TYPE_SIMPLE && ia->object->resolved_type.name &&
            strcmp(ia->object->resolved_type.name, "str") == 0) {
            int tstr = lower_expr(ia->object, s);
            int tidx = lower_expr(ia->index, s);
            int tval = lower_expr(ia->value, s);
            int taddr = alloc_temp(s);
            IRInstr *add = ir_emit(s->mod, IR_ADD);
            add->dest = irop_temp(taddr); add->src1 = irop_temp(tstr); add->src2 = irop_temp(tidx);
            IRInstr *st = ir_emit(s->mod, IR_STORE_PTR);
            st->src1 = irop_temp(taddr); st->src2 = irop_temp(tval);
            st->str_extra = strdup("uint8");
            break;
        }
        int tobj;
        int is_flat_store = 0;
        const char *flat_store_elem_type = NULL;
        /* Same logic as NODE_INDEX: use IR_ADDROF for static array objects. */
        int fixed = lower_fixed_field(ia->object, s, &flat_store_elem_type);
        if (fixed >= 0) {
            tobj = fixed;
            is_flat_store = 1;
        } else if (ia->object->type == NODE_IDENTIFIER) {
            const char *oname = ((IdentifierNode *)ia->object)->name;
            const LocalStaticAlias *lsa = lower_find_local_static(s, oname);
            if (lsa && lsa->array_size > 0) {
                is_flat_store = 1;
                tobj = alloc_temp(s);
                IRInstr *af   = ir_emit(s->mod, IR_ADDROF);
                af->dest      = irop_temp(tobj);
                af->str_extra = strdup(lsa->mangled_name);
                for (int _i = 0; _i < s->static_var_count; _i++) {
                    if (s->static_vars[_i].name &&
                        strcmp(s->static_vars[_i].name, lsa->mangled_name) == 0) {
                        flat_store_elem_type = s->static_vars[_i].type_name;
                        break;
                    }
                }
            } else {
                const char *top_type = lower_find_top_static_array_type(s, oname);
                if (top_type) {
                    is_flat_store = 1;
                    flat_store_elem_type = top_type;
                    tobj = alloc_temp(s);
                    IRInstr *af   = ir_emit(s->mod, IR_ADDROF);
                    af->dest      = irop_temp(tobj);
                    af->str_extra = strdup(oname);
                } else {
                    tobj = lower_expr(ia->object, s);
                }
            }
        } else {
            tobj = lower_expr(ia->object, s);
        }
        int tidx = lower_expr(ia->index, s);
        int tval = is_flat_store ? lower_expr(ia->value, s) : lower_stored_value(ia->value, s);
        IRInstr *ins   = ir_emit(s->mod, IR_ARRAY_STORE);
        ins->src1      = irop_temp(tobj);
        ins->src2      = irop_temp(tidx);
        ins->extra_src = irop_temp(tval);
        if (is_flat_store) {
            ins->extra_int = 1;
            ins->str_extra = flat_store_elem_type ? strdup(flat_store_elem_type) : NULL;
        }
        break;
    }

    case NODE_RETURN: {
        ReturnNode *ret = (ReturnNode *)node;
        IROperand ret_src = {.kind = IROP_NONE};
        if (ret->value && s->fn_sret && lower_is_value_struct(s, &ret->value->resolved_type)) {
            /* struct result: copy into the caller's buffer (hidden first parameter) */
            int size = ast_class_byte_size(s->mod->classes, s->mod->class_count, s->fn_sret);
            int tsrc = lower_struct_value_addr(ret->value, s);
            int tdst = alloc_temp(s);
            IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR);
            lv->dest = irop_temp(tdst);
            lv->str_extra = strdup("__sret");
            lower_emit_memcpy(s, tdst, tsrc, size);
            ret_src = irop_temp(tdst);
        } else if (ret->value) {
            int tr = lower_expr(ret->value, s);
            /* convert to the declared float width / int-ness: `float32 f(float32 a) { return a * 2.0; }`
               computes in float64 and must hand back a float32 */
            const char *want = s->fn_ret ? lower_float_type_name(s->fn_ret) : NULL;
            const char *have = lower_float_type_name(&ret->value->resolved_type);
            int want_int = s->fn_ret && s->fn_ret->kind == TYPE_SIMPLE && s->fn_ret->name &&
                           (!strcmp(s->fn_ret->name, "int") || !strcmp(s->fn_ret->name, "int64"));
            const char *conv = NULL;
            if (want) conv = want;      /* the front end's static type can disagree with the width MIR computed in */
            (void)have;
            if (!want && want_int && have) conv = "int";
            if (conv) {
                int tc = alloc_temp(s);
                IRInstr *c = ir_emit(s->mod, IR_CAST);
                c->dest = irop_temp(tc); c->src1 = irop_temp(tr); c->str_extra = strdup(conv);
                tr = tc;
            }
            ret_src = irop_temp(tr);
        }
        emit_defers(s); /* after the value is computed, before leaving */
        if (s->has_arena) emit_arena_free(s);
        IRInstr *ins = ir_emit(s->mod, IR_RETURN);
        ins->src1 = ret_src;
        break;
    }

    case NODE_IF: {
        IfNode *nd = (IfNode *)node;
        int lbl_else = alloc_label(s);
        int lbl_end  = alloc_label(s);
        if (nd->else_body && nd->else_count > 0) {
            lower_jump_if(nd->condition, lbl_else, s, 0);
            lower_stmts(nd->then_body, nd->then_count, s);
            { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_end); }
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_else); }
            lower_stmts(nd->else_body, nd->else_count, s);
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
        } else {
            lower_jump_if(nd->condition, lbl_end, s, 0);
            lower_stmts(nd->then_body, nd->then_count, s);
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
        }
        break;
    }

    case NODE_WHILE: {
        WhileNode *nd = (WhileNode *)node;
        int lbl_loop = alloc_label(s);
        int lbl_end  = alloc_label(s);
        loop_push(s, lbl_end, lbl_loop);
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_loop); }
        lower_jump_if(nd->condition, lbl_end, s, 0);
        lower_stmts(nd->body, nd->body_count, s);
        { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_loop); }
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
        loop_pop(s);
        break;
    }

    case NODE_FOR: {
        ForNode *nd = (ForNode *)node;
        int lbl_loop = alloc_label(s);
        int lbl_post = alloc_label(s);
        int lbl_end  = alloc_label(s);
        if (nd->init) lower_stmt(nd->init, s);
        loop_push(s, lbl_end, lbl_post);
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_loop); }
        if (nd->condition) {
            lower_jump_if(nd->condition, lbl_end, s, 0);
        }
        lower_stmts(nd->body, nd->body_count, s);
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_post); }
        if (nd->post) lower_stmt(nd->post, s);
        { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_loop); }
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
        loop_pop(s);
        break;
    }

    case NODE_FOR_IN: {
        ForInNode *fi = (ForInNode *)node;
        int lbl_loop = alloc_label(s);
        int lbl_post = alloc_label(s);
        int lbl_end  = alloc_label(s);
        int uid      = alloc_label(s); /* unique id for hidden names */

        char arr_nm[64], len_nm[64], idx_nm[64];
        snprintf(arr_nm, sizeof(arr_nm), "__for_arr_%d", uid);
        snprintf(len_nm, sizeof(len_nm), "__for_len_%d", uid);
        snprintf(idx_nm, sizeof(idx_nm), "__for_idx_%d", uid);

        /* Allocate hidden locals */
        emit_alloca(s, arr_nm, "ptr",  TYPE_SIMPLE);
        emit_alloca(s, len_nm, "int",  TYPE_SIMPLE);
        emit_alloca(s, idx_nm, "int",  TYPE_SIMPLE);
        /* Determine element type for loop variable */
        const char *elem_type = NULL;
        if (fi->collection->resolved_type.kind == TYPE_ARRAY &&
            fi->collection->resolved_type.elem_type_count > 0)
            elem_type = fi->collection->resolved_type.elem_types[0].name;
        const Type *ct = &fi->collection->resolved_type;
        int over_str = ct->kind == TYPE_SIMPLE && ct->name && !strcmp(ct->name, "str");
        if (over_str) elem_type = "int";
        /* a struct element is declared below as `T x = arr[idx];`, which copies it */
        int over_struct = ct->kind == TYPE_ARRAY && ct->elem_type_count > 0 &&
                          lower_is_value_struct(s, &ct->elem_types[0]);
        if (!over_struct) emit_alloca(s, fi->var_name, elem_type, TYPE_SIMPLE);

        /* Evaluate collection → store in arr_nm */
        int tarr = lower_expr(fi->collection, s);
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(arr_nm); sv->src1 = irop_temp(tarr); }

        /* len = arr.len */
        int tlen = alloc_temp(s);
        if (over_str) {
            IROperand *ops = malloc(sizeof(IROperand));
            ops[0] = irop_temp(tarr);
            IRInstr *c = ir_emit(s->mod, IR_CALL);
            c->dest = irop_temp(tlen); c->str_extra = strdup("_rt_strlen");
            c->args = ops; c->arg_count = 1;
        } else {
            IRInstr *al = ir_emit(s->mod, IR_ARRAY_LEN); al->dest = irop_temp(tlen); al->src1 = irop_temp(tarr);
        }
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(len_nm); sv->src1 = irop_temp(tlen); }

        /* idx = 0 */
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(idx_nm); sv->src1 = irop_const_int(0); }

        /* `continue` must land on lbl_post (the idx++ step below), NOT
           lbl_loop (the top, before the bounds check / element load) — the
           same continue-target-is-the-increment-not-the-condition-top
           pattern NODE_FOR already uses. Pointing it at lbl_loop instead
           (copy-pasted from NODE_WHILE, which has no separate increment
           step so that's correct there) meant `continue` skipped idx++
           entirely: it jumped straight back to re-loading arr[idx] at the
           SAME idx forever, hanging on the first `continue` any for-in body
           ever hit. */
        loop_push(s, lbl_end, lbl_post);
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_loop); }

        /* if idx >= len: break */
        int tidx = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tidx); lv->str_extra = strdup(idx_nm); }
        int tlen2 = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tlen2); lv->str_extra = strdup(len_nm); }
        int tcmp = alloc_temp(s);
        { IRInstr *ge = ir_emit(s->mod, IR_GE); ge->dest = irop_temp(tcmp); ge->src1 = irop_temp(tidx); ge->src2 = irop_temp(tlen2); }
        { IRInstr *j = ir_emit(s->mod, IR_JUMP_IF); j->src1 = irop_temp(tcmp); j->src2 = irop_label(lbl_end); }

        if (over_struct) {
            IdentifierNode *a = make_identifier(strdup(arr_nm)), *i = make_identifier(strdup(idx_nm));
            a->base.resolved_type = *ct;
            i->base.resolved_type = make_simple_type("int", 0);
            IndexNode *ix = calloc(1, sizeof(IndexNode));
            ix->base.type = NODE_INDEX;
            ix->base.resolved_type = ct->elem_types[0];
            ix->object = (ASTNode *)a; ix->index = (ASTNode *)i;
            VarDeclNode *vd = make_var_decl(ct->elem_types[0], fi->var_name, (ASTNode *)ix);
            vd->base.resolved_type = ct->elem_types[0];
            lower_stmt((ASTNode *)vd, s);
        } else {
        int tarr2 = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tarr2); lv->str_extra = strdup(arr_nm); }
        int tidx2 = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tidx2); lv->str_extra = strdup(idx_nm); }
        int telem = alloc_temp(s);
        if (over_str) {
            int taddr = alloc_temp(s);
            IRInstr *add = ir_emit(s->mod, IR_ADD); add->dest = irop_temp(taddr); add->src1 = irop_temp(tarr2); add->src2 = irop_temp(tidx2);
            IRInstr *ld = ir_emit(s->mod, IR_LOAD_PTR); ld->dest = irop_temp(telem); ld->src1 = irop_temp(taddr); ld->str_extra = strdup("uint8");
        } else {
            IRInstr *al = ir_emit(s->mod, IR_ARRAY_LOAD); al->dest = irop_temp(telem); al->src1 = irop_temp(tarr2); al->src2 = irop_temp(tidx2);
            const char *fl = lower_array_elem_float(&fi->collection->resolved_type); if (fl) al->str_extra2 = strdup(fl);
        }
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(fi->var_name); sv->src1 = irop_temp(telem); }
        }

        lower_stmts(fi->body, fi->body_count, s);

        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_post); }
        /* idx++ */
        int tidx3 = alloc_temp(s);
        { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tidx3); lv->str_extra = strdup(idx_nm); }
        int tinc = alloc_temp(s);
        { IRInstr *add = ir_emit(s->mod, IR_ADD); add->dest = irop_temp(tinc); add->src1 = irop_temp(tidx3); add->src2 = irop_const_int(1); }
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(idx_nm); sv->src1 = irop_temp(tinc); }
        { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_loop); }
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
        loop_pop(s);
        break;
    }

    case NODE_SWITCH: {
        SwitchNode *sw = (SwitchNode *)node;
        int uid = alloc_label(s);
        char subj_nm[64]; snprintf(subj_nm, sizeof(subj_nm), "__switch_%d", uid);
        emit_alloca(s, subj_nm, "int", TYPE_SIMPLE);
        int tsubj = lower_expr(sw->subject, s);
        { IRInstr *sv = ir_emit(s->mod, IR_STORE_VAR); sv->str_extra = strdup(subj_nm); sv->src1 = irop_temp(tsubj); }

        int lbl_end = alloc_label(s);
        int lbl_default = lbl_end;
        int *arm_lbls = malloc(sw->case_count * sizeof(int));
        for (int i = 0; i < sw->case_count; i++) arm_lbls[i] = alloc_label(s);

        /* comparison chain */
        for (int i = 0; i < sw->case_count; i++) {
            SwitchCaseNode *arm = sw->cases[i];
            if (!arm || arm->is_default) { lbl_default = arm_lbls[i]; continue; }
            int tsubj2 = alloc_temp(s);
            { IRInstr *lv = ir_emit(s->mod, IR_LOAD_VAR); lv->dest = irop_temp(tsubj2); lv->str_extra = strdup(subj_nm); }
            int tval = lower_expr(arm->value, s);
            int tcmp = alloc_temp(s);
            const Type *st = &sw->subject->resolved_type;
            if (st->kind == TYPE_SIMPLE && st->name && !strcmp(st->name, "str")) {
                /* compare the bytes, like `==` */
                IROperand *ops = malloc(2 * sizeof(IROperand));
                ops[0] = irop_temp(tsubj2); ops[1] = irop_temp(tval);
                IRInstr *c = ir_emit(s->mod, IR_CALL);
                c->dest = irop_temp(tcmp); c->str_extra = strdup("hylian_str_eq");
                c->args = ops; c->arg_count = 2;
            } else {
                IRInstr *eq = ir_emit(s->mod, IR_EQ); eq->dest = irop_temp(tcmp); eq->src1 = irop_temp(tsubj2); eq->src2 = irop_temp(tval);
            }
            { IRInstr *ji = ir_emit(s->mod, IR_JUMP_IF); ji->src1 = irop_temp(tcmp); ji->src2 = irop_label(arm_lbls[i]); }
        }
        { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_default); }

        /* arm bodies */
        for (int i = 0; i < sw->case_count; i++) {
            SwitchCaseNode *arm = sw->cases[i];
            if (!arm) continue;
            { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(arm_lbls[i]); }
            lower_stmts(arm->body, arm->body_count, s);
            { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl_end); }
        }
        { IRInstr *lb = ir_emit(s->mod, IR_LABEL); lb->dest = irop_label(lbl_end); }
        free(arm_lbls);
        break;
    }

    case NODE_BREAK: {
        int lbl = loop_break(s);
        if (lbl >= 0) { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl); }
        break;
    }
    case NODE_CONTINUE: {
        int lbl = loop_cont(s);
        if (lbl >= 0) { IRInstr *j = ir_emit(s->mod, IR_JUMP); j->src1 = irop_label(lbl); }
        break;
    }

    case NODE_ASM_BLOCK: {
        AsmBlockNode *ab = (AsmBlockNode *)node;
        IRInstr *ins   = ir_emit(s->mod, IR_ASM_BLOCK);
        ins->str_extra = strdup(ab->body);
        break;
    }

    case NODE_STATIC_VAR: {

        StaticVarNode *sv = (StaticVarNode *)node;

        /* Guard: cap the alias table */
        if (s->local_static_alias_count >= MAX_LOCAL_STATIC_ALIASES) break;

        int uid = alloc_label(s);
        char mangled[256];
        snprintf(mangled, sizeof(mangled), "__static_%d__%s", uid, sv->var_name);
        char *mangled_name = strdup(mangled);

        const char *type_str =
            (sv->var_type.kind == TYPE_SIMPLE && sv->var_type.name)
            ? sv->var_type.name : "int";

        /* Emit the IR_STATIC_VAR so codegen pre-scan registers the .data label */
        IRInstr *ins    = ir_emit(s->mod, IR_STATIC_VAR);
        ins->str_extra  = mangled_name;
        ins->str_extra2 = strdup(type_str);
        if (sv->initializer && sv->initializer->type == NODE_LITERAL) {
            LiteralNode *lit = (LiteralNode *)sv->initializer;
            if (lit->lit_type == LIT_INT)
                ins->src1 = irop_const_int(atol(lit->value));
            else if (lit->lit_type == LIT_FLOAT)
                ins->src1 = irop_const_float(atof(lit->value));
            else if (lit->lit_type == LIT_STRING)
                ins->src1 = irop_const_str(strdup(lit->value));
            else
                ins->src1 = irop_const_int(0);
        } else if (sv->initializer && sv->initializer->type == NODE_UNARY_OP) {
            /* Handle unary minus applied to a literal: -520.0, -1, etc. */
            UnaryOpNode *un = (UnaryOpNode *)sv->initializer;
            if (strcmp(un->op, "-") == 0 && un->operand &&
                un->operand->type == NODE_LITERAL) {
                LiteralNode *lit = (LiteralNode *)un->operand;
                if (lit->lit_type == LIT_FLOAT)
                    ins->src1 = irop_const_float(-atof(lit->value));
                else if (lit->lit_type == LIT_INT)
                    ins->src1 = irop_const_int(-atol(lit->value));
                else
                    ins->src1 = irop_const_int(0);
            } else {
                ins->src1 = irop_const_int(0);
            }
        } else if (sv->initializer && sv->initializer->type == NODE_IDENTIFIER) {
            /* Resolve identifier — scan already-emitted IR_STATIC_VAR instructions */
            const char *ref_name = ((IdentifierNode *)sv->initializer)->name;
            long resolved = 0;
            for (int j = 0; j < s->mod->instr_count; j++) {
                if (s->mod->instrs[j].op == IR_STATIC_VAR &&
                    s->mod->instrs[j].str_extra &&
                    strcmp(s->mod->instrs[j].str_extra, ref_name) == 0 &&
                    s->mod->instrs[j].src1.kind == IROP_CONST_INT) {
                    resolved = s->mod->instrs[j].src1.int_val;
                    break;
                }
            }
            ins->src1 = irop_const_int(resolved);
        } else {
            ins->src1 = irop_const_int(0);
        }
        ins->extra_int = (sv->is_const ? 1 : 0) | (sv->array_size << 1);

        /* Register in LowerState so lower_static_aggregate_type() works */
        lower_register_static_var(s, mangled_name, type_str);

        /*
         * Register the orig → mangled alias so that every LOAD_VAR /
         * STORE_VAR / ADDROF that references sv->var_name by its original
         * name is transparently rewritten to the mangled .data label.
         * This avoids the need for a separate rename pass over the IR.
         */
        LocalStaticAlias *alias =
            &s->local_static_aliases[s->local_static_alias_count++];
        alias->orig_name    = sv->var_name;   /* points into AST, stable */
        alias->mangled_name = mangled_name;   /* heap-allocated above     */
        alias->array_size   = sv->array_size;
        break;
    }

    default:
        lower_expr(node, s); /* result discarded */
        break;
    }
}


/* The pure-Hylian implementation of `new`'s own arena machinery
   (stdlib/mem.hy, plus array.hy's and runtime.hy's equally early-bootstrap
   allocator/print primitives). Every non-naked function's prologue calls
   arena_init(slot) and its epilogue calls arena_free(slot) - fine for
   ordinary code, but fatal for these specific functions: arena_init calling
   arena_init (via its own auto-injected prologue) recurses forever, and the
   same cycle reaches every function below it in the bootstrap chain. These
   used to be marked `naked` for exactly this reason, but `naked` also
   (correctly, now that it actually does what its name says) skips SysV
   param-to-local-slot copying and frame setup, which these ordinary
   parameter-taking functions need. So the arena bypass is keyed on name
   here instead, leaving `naked` free to mean what it says for real ISR/
   syscall-entry code. */
static int is_arena_bootstrap_fn(const char *name) {
    if (!name) return 0;
    static const char *names[] = {
        "arena_init", "arena_alloc", "arena_free", "_arena_new_block",
        "_mem_raw_alloc", "_mem_raw_free",
        "hylian_multi_alloc", "hylian_closure_alloc", "hylian_clo_set", "hylian_clo_get", "hylian_make_err", "Error_message", "Error_code",
        "_arr_raw_alloc", "_arr_raw_free", "_arr_load", "_arr_store",
        "_arr_class", "_arr_bump", "_arr_data_alloc", "_arr_data_free", "_arr_hdr_alloc", "hylian_oob", "_rt_err",
        "hylian_array_alloc", "hylian_array_free", "_arr_grow", "hylian_array_zeros",
        "hylian_array_push", "hylian_array_pop",
        "hylian_array_get", "hylian_array_set",
        "hylian_print", "hylian_println", "hylian_int_to_str",
        "hylian_str_alloc", "_rt_strlen", "hylian_str_concat", "hylian_str_eq", "hylian_str_cmp", "hylian_str_from_int",
        "hylian_str_from_bool", "_rt_put", "hylian_float_to_str", "hylian_str_from_float",
        "hylian_panic",
        NULL
    };
    for (int i = 0; names[i]; i++)
        if (strcmp(name, names[i]) == 0) return 1;
    /* the collector in mem.hy: gc_alloc, gc_free and the _gc_* helpers */
    if (strncmp(name, "gc_", 3) == 0 || strncmp(name, "_gc_", 4) == 0) return 1;
    return 0;
}

static void lower_func_body(
    const char  *name,
    ASTNode    **params,    int param_count,
    ASTNode    **body,      int body_count,
    int          is_main,
    int          is_naked,
    int          has_self,   /* 1 if method/ctor (rdi = self) */
    const char  *class_name,
    LowerState  *s)
{
    /* a function returning a struct by value takes a hidden first parameter: the
       address of the caller's result buffer */
    ASTNode *sret_params[40];
    s->fn_sret = s->pending_sret;
    s->pending_sret = NULL;
    s->fn_ret = s->pending_ret;
    s->pending_ret = NULL;
    if (s->fn_sret && !has_self && param_count < 32) {
        VarDeclNode *sp = calloc(1, sizeof(VarDeclNode));
        sp->base.type = NODE_VAR_DECL;
        sp->var_name = strdup("__sret");
        sp->var_type.kind = TYPE_SIMPLE;
        sp->var_type.name = strdup("int");
        sret_params[0] = (ASTNode *)sp;
        for (int i = 0; i < param_count; i++) sret_params[i + 1] = params[i];
        params = sret_params;
        param_count++;
    } else {
        s->fn_sret = NULL;
    }
    s->cur_body = body; s->cur_body_count = body_count;
    s->next_temp   = 0;
    s->class_name  = class_name;
    s->local_name_count = 0;          /* fresh local-name table per function */
    s->struct_param_count = 0;
    s->local_static_alias_count = 0;  /* fresh alias table per function */
    s->in_unsafe   = 0;
    /* naked functions skip arena entirely; so do the arena/print bootstrap
       primitives themselves, by name, to avoid recursing into their own
       auto-injected arena_init/arena_free calls (see is_arena_bootstrap_fn). */
    s->has_arena   = !is_naked && !is_arena_bootstrap_fn(name);
    s->arena_used  = 0;
    s->arena_glue_count = 0;

    /* IR_FUNC_BEGIN.
       ir_emit() may realloc() mod->instrs, which invalidates every IRInstr*
       previously handed out.  Remember this instruction's INDEX and re-derive
       the pointer after any emitting call rather than holding `begin` across
       one — the parameter-ALLOCA loop below emits, and reading `begin->params`
       afterwards was a use-after-free that crashed the compiler outright. */
    int begin_idx = s->mod->instr_count;
    IRInstr *begin = ir_emit(s->mod, IR_FUNC_BEGIN);
    begin->str_extra = strdup(name);
    begin->extra_int = is_main | (is_naked << 1);

    /* Build param list (self first if method/ctor) */
    /* Parameters past the sixth are passed on the stack (SysV); the backend's
       prologue copies them into their local slots. A generous cap, not a
       register limit. */
    int max_params = has_self ? 31 : 32;
    int nparams = param_count > max_params ? max_params : param_count;
    int total_params = has_self ? nparams + 1 : nparams;
    if (total_params > 0) {
        begin->params     = calloc(total_params, sizeof(IRParam));
        begin->param_count = total_params;
        int pi = 0;
        if (has_self) {
            begin->params[pi].name      = strdup("self");
            begin->params[pi].type_name = class_name ? strdup(class_name) : NULL;
            begin->params[pi].type_kind = TYPE_SIMPLE;
            pi++;
        }
        for (int i = 0; i < nparams; i++, pi++) {
            ASTNode *p = params[i];
            if (p->type == NODE_VAR_DECL) {
                VarDeclNode *vd = (VarDeclNode *)p;
                begin->params[pi].name      = vd->var_name ? strdup(vd->var_name) : NULL;
                begin->params[pi].type_name = (vd->var_type.kind == TYPE_SIMPLE && vd->var_type.name)
                                              ? strdup(vd->var_type.name) : NULL;
                begin->params[pi].type_kind = vd->var_type.kind;
            } else if (p->type == NODE_IDENTIFIER) {
                begin->params[pi].name = strdup(((IdentifierNode *)p)->name);
            }
        }
    }

    /* Emit ALLOCA for each parameter (so the codegen can assign stack slots).
       `begin` is stale after the first emit_alloca(), so snapshot the param
       array pointer first — the IRParam array itself is a separate heap
       allocation and is NOT moved by ir_emit()'s realloc, only the IRInstr
       that points at it is. */
    IRParam *param_list = s->mod->instrs[begin_idx].params;
    for (int i = 0; i < total_params; i++) {
        if (!param_list[i].name) continue;
        /* Note by-value struct params: they carry a pointer to the caller's
           copy, so field access on them loads rather than addrofs. */
        if (param_list[i].type_kind == TYPE_SIMPLE && param_list[i].type_name &&
            ast_is_value_aggregate(s->mod->classes, s->mod->class_count,
                                   param_list[i].type_name) &&
            !(has_self && i == 0) &&
            s->struct_param_count < 32) {
            s->struct_param_names[s->struct_param_count++] = param_list[i].name;
        }
        emit_alloca(s, param_list[i].name,
                    param_list[i].type_name,
                    param_list[i].type_kind);
    }

    /* Inject hidden arena local + arena_init call for non-naked functions */
    if (s->has_arena) {
        /* ALLOCA __arena__ as an opaque 16-byte struct on the stack */
        emit_alloca(s, "__arena__", "Arena", TYPE_SIMPLE);

        /* arena_init(&__arena__) */
        int glue_start = s->mod->instr_count;
        int t_aptr = alloc_temp(s);
        IRInstr *addrof = ir_emit(s->mod, IR_ADDROF);
        addrof->dest      = irop_temp(t_aptr);
        addrof->str_extra = strdup("__arena__");

        IRInstr *init_call = ir_emit(s->mod, IR_CALL);
        init_call->str_extra = strdup("arena_init");
        init_call->dest      = irop_temp(alloc_temp(s));
        init_call->args      = malloc(sizeof(IROperand));
        init_call->args[0]   = irop_temp(t_aptr);
        init_call->arg_count = 1;
        arena_glue_note(s, glue_start);
    }

    /* defer: find them, clear their flags, then lower the body and run the
       armed ones if the function falls off its end */
    s->defer_count = 0;
    s->defer_emitting = 0;
    collect_defers_list(body, body_count, s);
    for (int i = 0; i < s->defer_count; i++) {
        emit_alloca(s, s->defers[i]->flag, "bool", TYPE_SIMPLE);
        IRInstr *z = ir_emit(s->mod, IR_STORE_VAR);
        z->str_extra = strdup(s->defers[i]->flag);
        z->src1 = irop_const_bool(0);
    }

    /* Lower body statements */
    lower_stmts(body, body_count, s);
    if (s->defer_count > 0 &&
        (s->mod->instr_count == 0 || s->mod->instrs[s->mod->instr_count - 1].op != IR_RETURN))
        emit_defers(s);
    s->defer_count = 0;

    /* Every explicit `return` already freed the arena (see NODE_RETURN). A
       function that can fall off its end additionally needs the arena freed
       and a return supplied, so the last instruction is always a terminator
       (mir_verify requires it). */
    if (s->mod->instr_count == 0 ||
        s->mod->instrs[s->mod->instr_count - 1].op != IR_RETURN) {
        if (s->has_arena) emit_arena_free(s);
        ir_emit(s->mod, IR_RETURN);
    }

    /* A function that never allocates from its arena doesn't need one: drop
       the arena_init/arena_free calls (an mmap + munmap per call otherwise). */
    if (s->has_arena && !s->arena_used) {
        for (int i = 0; i < s->arena_glue_count; i++)
            s->mod->instrs[s->arena_glue[i]].op = IR_NOP;
    }

    ir_emit(s->mod, IR_FUNC_END);
    s->fn_sret = NULL;
    s->fn_ret = NULL;
    s->class_name = NULL;
}


/* Fold an expression to a compile-time integer constant, for a struct
   literal used as a static initializer (see fold_struct_literal_to_bytes
   below). Handles the shapes that actually show up in that position: int
   literals, negative int literals, `nil` (0), and `cast<T>(expr)` (the cast
   itself is a no-op for constant-folding purposes - just fold what's being
   cast). Anything else (a variable, a function call, ...) isn't something
   this can know the value of before the program runs, so it fails rather
   than guessing 0 and silently laying out the wrong bytes. */

/* Compile-time evaluation of a constant expression for a static initializer
   (`int g = 3 * 4 + 1;`, `float f = 0.0 - 2.25;`). */
typedef struct { int is_float; long i; double f; } CVal;
static int fold_cexpr(ASTNode *n, CVal *o) {
    if (!n) return 0;
    if (n->type == NODE_LITERAL) {
        LiteralNode *l = (LiteralNode *)n;
        if (l->lit_type == LIT_INT)   { o->is_float = 0; o->i = atol(l->value); return 1; }
        if (l->lit_type == LIT_FLOAT) { o->is_float = 1; o->f = atof(l->value); return 1; }
        if (l->lit_type == LIT_BOOL)  { o->is_float = 0; o->i = strcmp(l->value, "true") == 0; return 1; }
        if (l->lit_type == LIT_NIL)   { o->is_float = 0; o->i = 0; return 1; }
        return 0;
    }
    if (n->type == NODE_UNARY_OP) {
        UnaryOpNode *u = (UnaryOpNode *)n; CVal a;
        if (u->postfix || !fold_cexpr(u->operand, &a)) return 0;
        *o = a;
        if (!strcmp(u->op, "-")) { if (a.is_float) o->f = -a.f; else o->i = (long)(0 - (unsigned long)a.i); return 1; }
        if (!strcmp(u->op, "~") && !a.is_float) { o->i = ~a.i; return 1; }
        if (!strcmp(u->op, "!") && !a.is_float) { o->i = !a.i; return 1; }
        return 0;
    }
    if (n->type == NODE_BINARY_OP) {
        BinaryOpNode *b = (BinaryOpNode *)n; CVal x, y;
        if (!strcmp(b->op, "cast")) return 0;
        if (!fold_cexpr(b->left, &x) || !fold_cexpr(b->right, &y)) return 0;
        const char *op = b->op;
        if (x.is_float || y.is_float) {
            double a = x.is_float ? x.f : (double)x.i, c = y.is_float ? y.f : (double)y.i;
            o->is_float = 1;
            if (!strcmp(op, "+")) o->f = a + c; else if (!strcmp(op, "-")) o->f = a - c;
            else if (!strcmp(op, "*")) o->f = a * c; else if (!strcmp(op, "/")) o->f = a / c;
            else return 0;
            return 1;
        }
        unsigned long ua = (unsigned long)x.i, uc = (unsigned long)y.i;
        o->is_float = 0;
        if (!strcmp(op, "+")) o->i = (long)(ua + uc); else if (!strcmp(op, "-")) o->i = (long)(ua - uc);
        else if (!strcmp(op, "*")) o->i = (long)(ua * uc);
        else if (!strcmp(op, "/")) { if (!y.i || (x.i == LONG_MIN && y.i == -1)) return 0; o->i = x.i / y.i; }
        else if (!strcmp(op, "%")) { if (!y.i || (x.i == LONG_MIN && y.i == -1)) return 0; o->i = x.i % y.i; }
        else if (!strcmp(op, "&")) o->i = x.i & y.i; else if (!strcmp(op, "|")) o->i = x.i | y.i;
        else if (!strcmp(op, "^")) o->i = x.i ^ y.i;
        else if (!strcmp(op, "<<")) o->i = (long)(ua << (uc & 63)); else if (!strcmp(op, ">>")) o->i = x.i >> (uc & 63);
        else return 0;
        return 1;
    }
    return 0;
}

static int fold_const_int(ASTNode *node, long *out) {
    if (!node) return 0;
    if (node->type == NODE_LITERAL) {
        LiteralNode *lit = (LiteralNode *)node;
        if (lit->lit_type == LIT_INT)  { *out = atol(lit->value); return 1; }
        if (lit->lit_type == LIT_NIL)  { *out = 0; return 1; }
        if (lit->lit_type == LIT_BOOL) { *out = (strcmp(lit->value, "true") == 0) ? 1 : 0; return 1; }
        return 0;
    }
    if (node->type == NODE_UNARY_OP) {
        UnaryOpNode *un = (UnaryOpNode *)node;
        if (strcmp(un->op, "-") == 0) {
            long v;
            if (!fold_const_int(un->operand, &v)) return 0;
            *out = -v;
            return 1;
        }
        return 0;
    }
    if (node->type == NODE_BINARY_OP) {
        BinaryOpNode *bin = (BinaryOpNode *)node;
        if (strcmp(bin->op, "cast") == 0) return fold_const_int(bin->left, out);
        return 0;
    }
    if (node->type == NODE_IDENTIFIER) {
        /* `nil` sometimes parses as a bare identifier rather than a LIT_NIL
           literal depending on context - treat it the same way. */
        IdentifierNode *id = (IdentifierNode *)node;
        if (strcmp(id->name, "nil") == 0) { *out = 0; return 1; }
        return 0;
    }
    return 0;
}

/* Compile-time-fold a struct-literal initializer (`ClassName { field: value,
   ... }`) into a raw byte buffer for a static's real initialized section
   data. This is deliberately separate from NODE_STRUCT_LITERAL's normal
   lowering (above, in lower_expr) which allocates a stack slot and emits
   runtime IR_SET_FIELD stores - fine for a local, useless for a static that
   something outside our own code (e.g. a bootloader) reads before any of
   our code has had a chance to run a single instruction. Any field the
   literal doesn't mention stays zero (calloc'd), matching a plain `Foo f;`
   zero-init. Returns NULL (after printing a diagnostic) if the class isn't
   known or a field's value isn't something fold_const_int can resolve at
   compile time - better than silently emitting wrong bytes for, say, a
   boot-protocol request the bootloader will then fail to recognize. */
static unsigned char *fold_struct_literal_to_bytes(StructLiteralNode *sl, LowerState *s, int *out_size) {
    ClassNode *cls = NULL;
    for (int i = 0; i < s->mod->class_count; i++) {
        if (s->mod->classes[i] && s->mod->classes[i]->name &&
            strcmp(s->mod->classes[i]->name, sl->class_name) == 0) {
            cls = s->mod->classes[i];
            break;
        }
    }
    if (!cls) {
        fprintf(stderr, "hylian: unknown class '%s' in static struct-literal initializer\n",
                sl->class_name);
        return NULL;
    }

    int total = ast_class_byte_size(s->mod->classes, s->mod->class_count, sl->class_name);
    unsigned char *buf = calloc(1, (size_t)total);

    for (int i = 0; i < sl->field_count; i++) {
        const char *fname = sl->field_names[i];
        ASTNode    *fval  = sl->field_values[i];

        FieldNode *fn = NULL;
        for (int fi = 0; fi < cls->field_count; fi++) {
            if (cls->fields[fi] && cls->fields[fi]->name && strcmp(cls->fields[fi]->name, fname) == 0) {
                fn = cls->fields[fi];
                break;
            }
        }
        if (!fn) {
            fprintf(stderr, "hylian: '%s' has no field '%s' (static struct-literal initializer)\n",
                    sl->class_name, fname);
            free(buf);
            return NULL;
        }

        int width = 8;
        int offset = ast_field_offset(s->mod->classes, s->mod->class_count,
                                      sl->class_name, fname, &width, NULL);
        if (offset < 0) {
            fprintf(stderr, "hylian: could not resolve offset of '%s.%s'\n", sl->class_name, fname);
            free(buf);
            return NULL;
        }

        if (fn->field_type.kind == TYPE_ARRAY && fn->field_type.fixed_size > 0) {
            if (fval->type != NODE_ARRAY_LITERAL) {
                fprintf(stderr, "hylian: '%s.%s' is a fixed-size array field - initialize it "
                                "with an array literal (e.g. [a, b, c])\n", sl->class_name, fname);
                free(buf);
                return NULL;
            }
            ArrayLiteralNode *al = (ArrayLiteralNode *)fval;
            if (al->elem_count != fn->field_type.fixed_size) {
                fprintf(stderr, "hylian: '%s.%s' expects exactly %d elements, got %d\n",
                        sl->class_name, fname, fn->field_type.fixed_size, al->elem_count);
                free(buf);
                return NULL;
            }
            int total_w = ast_field_byte_width(s->mod->classes, s->mod->class_count, fn);
            int elem_w  = total_w / fn->field_type.fixed_size;
            for (int ei = 0; ei < al->elem_count; ei++) {
                long v;
                if (!fold_const_int(al->elements[ei], &v)) {
                    fprintf(stderr, "hylian: '%s.%s[%d]' is not a compile-time constant\n",
                            sl->class_name, fname, ei);
                    free(buf);
                    return NULL;
                }
                memcpy(buf + offset + ei * elem_w, &v, (size_t)elem_w);
            }
        } else {
            long v;
            if (!fold_const_int(fval, &v)) {
                fprintf(stderr, "hylian: '%s.%s' is not a compile-time constant\n",
                        sl->class_name, fname);
                free(buf);
                return NULL;
            }
            memcpy(buf + offset, &v, (size_t)width);
        }
    }

    *out_size = total;
    return buf;
}


IRModule *lower_program(ProgramNode *prog) {
    g_lower_prog = prog;
    IRModule  *mod = ir_module_new();
    LowerState s   = { .mod = mod, .next_temp = 0, .next_label = 0, .loop_top = 0 };

    /* Collect class / enum metadata */
    for (int i = 0; i < prog->decl_count; i++) {
        ASTNode *decl = prog->declarations[i];
        if (!decl) continue;
        if (decl->type == NODE_CLASS) {
            mod->classes = realloc(mod->classes, (mod->class_count + 1) * sizeof(ClassNode *));
            mod->classes[mod->class_count++] = (ClassNode *)decl;
        } else if (decl->type == NODE_ENUM) {
            mod->enums = realloc(mod->enums, (mod->enum_count + 1) * sizeof(EnumNode *));
            mod->enums[mod->enum_count++] = (EnumNode *)decl;
        } else if (decl->type == NODE_MODULE) {
            ModuleNode *mn = (ModuleNode *)decl;
            if (module_count < 64)
                module_names[module_count++] = mn->name;
        }
    }

    /* Collect std includes */
    for (int i = 0; i < prog->include_count; i++) {
        mod->includes = realloc(mod->includes, (mod->include_count + 1) * sizeof(char *));
        mod->includes[mod->include_count++] = prog->includes[i];
    }

    /* Pre-scan: build a name→int_val table for all literal-initialised const
     * statics across the whole program (including .hyi-origin SDL constants
     * that appear later in the declaration list).  This lets us resolve
     * cross-references like `const int EVT_QUIT = SDL_QUIT` even when the
     * referenced constant hasn't been emitted to IR yet. */
    #define MAX_CONST_PRELOAD 4096
    struct { const char *name; long val; } const_preload[MAX_CONST_PRELOAD];
    int const_preload_count = 0;
    for (int i = 0; i < prog->decl_count && const_preload_count < MAX_CONST_PRELOAD; i++) {
        ASTNode *decl = prog->declarations[i];
        if (!decl || decl->type != NODE_STATIC_VAR) continue;
        StaticVarNode *sv_pre = (StaticVarNode *)decl;
        if (!sv_pre->is_const || !sv_pre->initializer) continue;
        if (sv_pre->initializer->type == NODE_LITERAL) {
            LiteralNode *lit = (LiteralNode *)sv_pre->initializer;
            if (lit->lit_type == LIT_INT) {
                const_preload[const_preload_count].name = sv_pre->var_name;
                const_preload[const_preload_count].val  = atol(lit->value);
                const_preload_count++;
            }
        }
    }
    /* Helper: look up a name in the preload table */
    #define RESOLVE_CONST_NAME(ref_name, out_val) do { \
        (out_val) = 0; \
        for (int _pi = 0; _pi < const_preload_count; _pi++) { \
            if (const_preload[_pi].name && strcmp(const_preload[_pi].name, (ref_name)) == 0) { \
                (out_val) = const_preload[_pi].val; break; \
            } \
        } \
    } while(0)

    /* Globals whose initializer is code (`static array<int> g = [1,2];`) are
       assigned at the top of main, in declaration order. */
    {
        ASTNode **init = NULL; int ninit = 0, warn_no_main = 0;
        for (int i = 0; i < prog->decl_count; i++) {
            StaticVarNode *sv = (StaticVarNode *)prog->declarations[i];
            if (!sv || sv->base.type != NODE_STATIC_VAR) continue;
            /* a string's address can't be put in .data yet (hygen has no data relocations) */
            int is_str = sv->initializer && sv->initializer->type == NODE_LITERAL &&
                         ((LiteralNode *)sv->initializer)->lit_type == LIT_STRING;
            if (!is_str && !ast_needs_runtime_init(sv->initializer)) continue;
            AssignNode *as = make_assign(sv->var_name, sv->initializer);
            if (!is_str) warn_no_main = 1;
            init = realloc(init, (ninit + 1) * sizeof(ASTNode *));
            init[ninit++] = (ASTNode *)as;
        }
        FuncNode *mainfn = NULL;
        for (int i = 0; i < prog->decl_count; i++) {
            FuncNode *fn = (FuncNode *)prog->declarations[i];
            if (fn && fn->base.type == NODE_FUNC && !strcmp(fn->name, "main")) mainfn = fn;
        }
        if (ninit && mainfn) {
            ASTNode **body = malloc((ninit + mainfn->body_count) * sizeof(ASTNode *));
            memcpy(body, init, ninit * sizeof(ASTNode *));
            memcpy(body + ninit, mainfn->body, mainfn->body_count * sizeof(ASTNode *));
            mainfn->body = body; mainfn->body_count += ninit;
        } else if (warn_no_main) {
            fprintf(stderr, "hylian: warning: no main() here, so globals with non-constant initializers start out empty\n");
        }
        free(init);
    }

    /* Lower top-level declarations */
    for (int i = 0; i < prog->decl_count; i++) {
        ASTNode *decl = prog->declarations[i];
        if (!decl) continue;

        if (decl->type == NODE_STATIC_VAR) {
            StaticVarNode *sv = (StaticVarNode *)decl;
            IRInstr *ins    = ir_emit(mod, IR_STATIC_VAR);
            ins->str_extra  = strdup(sv->var_name);
            ins->str_extra2 = (sv->var_type.kind == TYPE_SIMPLE && sv->var_type.name)
                              ? strdup(sv->var_type.name) : strdup("int");
            ins->str_extra3 = sv->section ? strdup(sv->section) : NULL;
            if (sv->initializer && sv->initializer->type == NODE_STRUCT_LITERAL) {
                int nbytes = 0;
                unsigned char *bytes = fold_struct_literal_to_bytes(
                    (StructLiteralNode *)sv->initializer, &s, &nbytes);
                if (bytes) {
                    ins->init_bytes     = bytes;
                    ins->init_bytes_len = nbytes;
                    /* str_extra2 (type name) already carries the class name
                       via var_type.name for a struct-typed static, so codegen
                       knows the right size even without src1. */
                }
                ins->src1 = irop_const_int(0);
            } else if (sv->initializer && sv->initializer->type == NODE_LITERAL) {
                LiteralNode *lit = (LiteralNode *)sv->initializer;
                if (lit->lit_type == LIT_INT)
                    ins->src1 = irop_const_int(atol(lit->value));
                else if (lit->lit_type == LIT_FLOAT)
                    ins->src1 = irop_const_float(atof(lit->value));
                else if (lit->lit_type == LIT_STRING)
                    ins->src1 = irop_const_str(strdup(lit->value));
                else
                    ins->src1 = irop_const_int(0);
            } else if (sv->initializer && sv->initializer->type == NODE_UNARY_OP) {
                UnaryOpNode *un = (UnaryOpNode *)sv->initializer;
                if (strcmp(un->op, "-") == 0 && un->operand &&
                    un->operand->type == NODE_LITERAL) {
                    LiteralNode *lit = (LiteralNode *)un->operand;
                    if (lit->lit_type == LIT_FLOAT)
                        ins->src1 = irop_const_float(-atof(lit->value));
                    else if (lit->lit_type == LIT_INT)
                        ins->src1 = irop_const_int(-atol(lit->value));
                    else
                        ins->src1 = irop_const_int(0);
                } else {
                    CVal cv;
                    if (fold_cexpr(sv->initializer, &cv))
                        ins->src1 = cv.is_float ? irop_const_float(cv.f) : irop_const_int(cv.i);
                    else ins->src1 = irop_const_int(0);
                }
            } else if (sv->initializer && sv->initializer->type == NODE_BINARY_OP) {
                CVal cv;
                int fl = ins->str_extra2 && (!strcmp(ins->str_extra2, "float") || !strcmp(ins->str_extra2, "float64") ||
                                             !strcmp(ins->str_extra2, "double") || !strcmp(ins->str_extra2, "float32"));
                if (fold_cexpr(sv->initializer, &cv))
                    ins->src1 = fl ? irop_const_float(cv.is_float ? cv.f : (double)cv.i)
                                   : irop_const_int(cv.is_float ? (long)cv.f : cv.i);
                else {
                    ins->src1 = irop_const_int(0);
                    fprintf(stderr, "hylian: warning: initializer of '%s' is not a compile-time constant; it starts out as 0\n", sv->var_name);
                }
            } else if (sv->initializer && sv->initializer->type == NODE_IDENTIFIER) {
                /* Resolve identifier via the pre-scan table */
                const char *ref_name = ((IdentifierNode *)sv->initializer)->name;
                long resolved = 0;
                RESOLVE_CONST_NAME(ref_name, resolved);
                ins->src1 = irop_const_int(resolved);
            } else {
                ins->src1 = irop_const_int(0);
            }
            ins->extra_int = (sv->is_const ? 1 : 0) | (sv->array_size << 1);
            /* Register flat-layout arrays so NODE_INDEX can tag them */
            if (sv->array_size > 0 && s.top_static_array_count < MAX_STATIC_LOWER) {
                const char *type_str =
                    (sv->var_type.kind == TYPE_SIMPLE && sv->var_type.name)
                    ? sv->var_type.name : "int";
                s.top_static_array_names[s.top_static_array_count] = sv->var_name;
                s.top_static_array_types[s.top_static_array_count] = type_str;
                s.top_static_array_count++;
            }

        } else if (decl->type == NODE_FUNC) {
            FuncNode *fn = (FuncNode *)decl;
            /* body_count == 0 means a vendor .hyi stub — no IR to emit */
            if (fn->body_count == 0) continue;
            /* Included functions are droppable if nothing reaches them. */
            if (decl->from_include) ir_mark_weak_func(mod, fn->name);
            s.pending_sret = lower_is_value_struct(&s, &fn->return_type) ? fn->return_type.name : NULL;
            s.pending_ret = &fn->return_type;
            ASTNode **fbody = fn->body; int fbody_count = fn->body_count;
            if (fn->is_lambda && fn->cap_count > 0) {
                /* a closure body starts by copying its captures out of the record */
                fbody = malloc((fbody_count + fn->cap_count + 1) * sizeof(ASTNode *));
                int n = 0;
                Type ut = make_simple_type("usize", 0);
                FuncCallNode *getenv_ = make_func_call("hylian_clo_get");
                getenv_->base.resolved_type = ut;
                fbody[n++] = (ASTNode *)make_var_decl(ut, "__env", (ASTNode *)getenv_);
                for (int i = 0; i < fn->cap_count; i++) {
                    FuncCallNode *cap = make_func_call("__clo_cap__");
                    cap->args = malloc(2 * sizeof(ASTNode *));
                    cap->args[0] = (ASTNode *)make_identifier("__env");
                    cap->args[0]->resolved_type = ut;
                    char idx[16]; snprintf(idx, sizeof idx, "%d", i);
                    cap->args[1] = (ASTNode *)make_literal(strdup(idx), LIT_INT);
                    cap->arg_count = 2;
                    cap->base.resolved_type = fn->cap_types[i];
                    fbody[n++] = (ASTNode *)make_var_decl(fn->cap_types[i], fn->cap_names[i], (ASTNode *)cap);
                }
                for (int i = 0; i < fn->body_count; i++) fbody[n++] = fn->body[i];
                fbody_count = n;
            }
            lower_func_body(fn->name,
                            fn->params, fn->param_count,
                            fbody,      fbody_count,
                            strcmp(fn->name, "main") == 0,
                            fn->is_naked,
                            0, NULL, &s);

        } else if (decl->type == NODE_CLASS) {
            ClassNode *cls = (ClassNode *)decl;

            /* Constructor — skip body-less .hyi stubs */
            if (cls->has_ctor) {
                char ctor_name[256];
                snprintf(ctor_name, sizeof(ctor_name), "%s__ctor", cls->name);
                if (decl->from_include) ir_mark_weak_func(mod, ctor_name);
                lower_func_body(ctor_name,
                                cls->ctor_params, cls->ctor_param_count,
                                cls->ctor_body,   cls->ctor_body_count,
                                0, 0, 1, cls->name, &s);
            }

            /* Methods — skip body-less .hyi stubs */
            for (int mi = 0; mi < cls->method_count; mi++) {
                MethodNode *m = cls->methods[mi];
                if (m->body_count == 0) continue;
                char mname[256];
                snprintf(mname, sizeof(mname), "%s_%s", cls->name, m->name);
                if (decl->from_include) ir_mark_weak_func(mod, mname);
                s.pending_ret = &m->return_type;
                lower_func_body(mname,
                                m->params, m->param_count,
                                m->body,   m->body_count,
                                0, m->is_naked, 1, cls->name, &s);
            }

        } else if (decl->type == NODE_ENUM) {
            /* Enums are metadata only — no IR instructions needed */
        } else if (decl->type == NODE_MODULE) {
            ModuleNode *mn = (ModuleNode *)decl;
            /* Set up the module context so intra-module calls can be mangled */
            s.current_module = mn->name;
            s.module_func_count = mn->func_count < 64 ? mn->func_count : 64;
            for (int _fi = 0; _fi < s.module_func_count; _fi++)
                s.module_func_names[_fi] = mn->funcs[_fi] ? mn->funcs[_fi]->name : NULL;
            for (int fi = 0; fi < mn->func_count; fi++) {
                FuncNode *fn = mn->funcs[fi];
                if (!fn || fn->body_count == 0) continue;
                /* Mangle: ModuleName__funcname */
                char mangled[256];
                snprintf(mangled, sizeof(mangled), "%s__%s", mn->name, fn->name);
                if (decl->from_include) ir_mark_weak_func(mod, mangled);
                s.pending_ret = &fn->return_type;
                lower_func_body(mangled,
                                fn->params, fn->param_count,
                                fn->body,   fn->body_count,
                                0, fn->is_naked, 0, NULL, &s);
            }
            /* Clear module context */
            s.current_module = NULL;
            s.module_func_count = 0;
            /* Lower static vars / consts inside the module.
               Mangle name to ModuleName__varname to avoid collisions. */
            for (int si = 0; si < mn->static_count; si++) {
                StaticVarNode *sv = mn->statics[si];
                if (!sv) continue;
                char mangled_var[256];
                snprintf(mangled_var, sizeof(mangled_var), "%s__%s", mn->name, sv->var_name);
                IRInstr *ins    = ir_emit(mod, IR_STATIC_VAR);
                ins->str_extra  = strdup(mangled_var);
                ins->str_extra2 = (sv->var_type.kind == TYPE_SIMPLE && sv->var_type.name)
                                  ? strdup(sv->var_type.name) : strdup("int");
                if (sv->initializer && sv->initializer->type == NODE_LITERAL) {
                    LiteralNode *lit = (LiteralNode *)sv->initializer;
                    if (lit->lit_type == LIT_INT)
                        ins->src1 = irop_const_int(atol(lit->value));
                    else if (lit->lit_type == LIT_FLOAT)
                        ins->src1 = irop_const_float(atof(lit->value));
                    else if (lit->lit_type == LIT_STRING)
                        ins->src1 = irop_const_str(strdup(lit->value));
                    else
                        ins->src1 = irop_const_int(0);
                } else if (sv->initializer && sv->initializer->type == NODE_UNARY_OP) {
                    UnaryOpNode *un = (UnaryOpNode *)sv->initializer;
                    if (strcmp(un->op, "-") == 0 && un->operand &&
                        un->operand->type == NODE_LITERAL) {
                        LiteralNode *lit = (LiteralNode *)un->operand;
                        if (lit->lit_type == LIT_FLOAT)
                            ins->src1 = irop_const_float(-atof(lit->value));
                        else if (lit->lit_type == LIT_INT)
                            ins->src1 = irop_const_int(-atol(lit->value));
                        else
                            ins->src1 = irop_const_int(0);
                    } else {
                        ins->src1 = irop_const_int(0);
                    }
                } else if (sv->initializer && sv->initializer->type == NODE_IDENTIFIER) {
                    const char *ref_name = ((IdentifierNode *)sv->initializer)->name;
                    long resolved = 0;
                    RESOLVE_CONST_NAME(ref_name, resolved);
                    /* Also try mangled sibling name if not found */
                    if (resolved == 0) {
                        char mangled_ref[256];
                        snprintf(mangled_ref, sizeof(mangled_ref), "%s__%s", mn->name, ref_name);
                        RESOLVE_CONST_NAME(mangled_ref, resolved);
                    }
                    ins->src1 = irop_const_int(resolved);
                } else {
                    ins->src1 = irop_const_int(0);
                }
                ins->extra_int = (sv->is_const ? 1 : 0) | (sv->array_size << 1);
                /* Register flat-layout module-level array for NODE_INDEX tagging */
                /* Module statics are accessed via their mangled name from inside */
                /* the module's functions, so register the mangled name.          */
                if (sv->array_size > 0 && s.top_static_array_count < MAX_STATIC_LOWER) {
                    const char *type_str =
                        (sv->var_type.kind == TYPE_SIMPLE && sv->var_type.name)
                        ? sv->var_type.name : "int";
                    s.top_static_array_names[s.top_static_array_count] = strdup(mangled_var);
                    s.top_static_array_types[s.top_static_array_count] = type_str;
                    s.top_static_array_count++;
                }
            }
        }
    } /* end for each decl */

    #undef RESOLVE_CONST_NAME
    #undef MAX_CONST_PRELOAD

    return mod;
}
