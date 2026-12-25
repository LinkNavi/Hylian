#include "ast.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void zero_resolved_type(ASTNode *n);
void ast_stamp(ASTNode *n);   /* for nodes the parser builds by hand */

/* Parse a raw interpolated string (with surrounding quotes) into segments.
   "hello {{name}}, you have {{count}} items!"
   becomes: [lit:"hello ", expr:"name", lit:", you have ", expr:"count", lit:" items!"] */
InterpStringNode *make_interp_string(const char *raw) {
    InterpStringNode *n = malloc(sizeof(InterpStringNode));
    n->base.type = NODE_INTERP_STRING;
    zero_resolved_type(&n->base);

    int raw_len = strlen(raw);
    // work in-place on a copy, no extra strncpy
    char *inner = strndup(raw + 1, raw_len - 2);

    // pre-count segments to avoid realloc loop
    int seg_cap = 4;
    n->seg_count = 0;
    n->segments = malloc(seg_cap * sizeof(InterpSegment));

    char *p = inner;
    char *start = p;

    while (*p) {
        if (p[0] == '{' && p[1] == '{') {
            if (p > start) {
                if (n->seg_count == seg_cap) { seg_cap *= 2; n->segments = realloc(n->segments, seg_cap * sizeof(InterpSegment)); }
                n->segments[n->seg_count++] = (InterpSegment){ .is_expr = 0, .text = strndup(start, p - start) };
            }
            p += 2;
            start = p;
            while (*p && !(p[0] == '}' && p[1] == '}')) p++;
            if (n->seg_count == seg_cap) { seg_cap *= 2; n->segments = realloc(n->segments, seg_cap * sizeof(InterpSegment)); }
            n->segments[n->seg_count++] = (InterpSegment){ .is_expr = 1, .text = strndup(start, p - start) };
            if (*p) p += 2;
            start = p;
        } else {
            p++;
        }
    }
    if (p > start)
        n->segments[n->seg_count++] = (InterpSegment){ .is_expr = 0, .text = strndup(start, p - start) };

    free(inner);
    return n;
}

ProgramNode *make_program() {
    ProgramNode *n = malloc(sizeof(ProgramNode));
    n->base.type = NODE_PROGRAM;
    zero_resolved_type(&n->base);
    n->declarations = NULL; n->decl_count = 0;
    n->includes = NULL; n->include_count = 0;
    n->cpp_includes = NULL; n->cpp_include_count = 0;
    n->links = NULL; n->link_count = 0;
    return n;
}

EnumNode *make_enum(char *name, int is_public) {
    EnumNode *n = malloc(sizeof(EnumNode));
    n->base.type = NODE_ENUM;
    zero_resolved_type(&n->base);
    n->name = strdup(name);
    n->is_public = is_public;
    n->variants = NULL;
    n->variant_count = 0;
    return n;
}

ClassNode *make_class(char *name, int is_public) {
    ClassNode *n = malloc(sizeof(ClassNode));
    n->base.type = NODE_CLASS;
    zero_resolved_type(&n->base);
    n->name = strdup(name); n->is_public = is_public;
    n->fields = NULL; n->field_count = 0;
    n->methods = NULL; n->method_count = 0;
    n->ctor_params = NULL; n->ctor_param_count = 0;
    n->ctor_body = NULL; n->ctor_body_count = 0;
    n->has_ctor = 0;
    n->is_union = 0;
    n->is_packed = 0;
    n->type_params = NULL; n->type_param_count = 0;
    return n;
}

MethodNode *make_method(Type return_type, char *name) {
    MethodNode *n = malloc(sizeof(MethodNode));
    n->base.type = NODE_METHOD;
    zero_resolved_type(&n->base);
    n->return_type = return_type; n->name = strdup(name);
    n->params = NULL; n->param_count = 0;
    n->body = NULL; n->body_count = 0;
    n->is_naked = 0;
    n->type_params = NULL; n->type_param_count = 0;
    return n;
}

FuncNode *make_func(Type return_type, char *name) {
    FuncNode *n = malloc(sizeof(FuncNode));
    n->base.type = NODE_FUNC;
    zero_resolved_type(&n->base);
    n->return_type = return_type; n->name = strdup(name);
    n->params = NULL; n->param_count = 0;
    n->body = NULL; n->body_count = 0;
    n->is_naked = 0;
    n->is_public = 0;
    n->module_name = NULL;
    n->type_params = NULL; n->type_param_count = 0;
    n->is_lambda = 0; n->cap_names = NULL; n->cap_types = NULL; n->cap_count = 0;
    n->is_extern = 0; n->is_variadic = 0;
    return n;
}

LambdaNode *make_lambda(ASTNode **params, int param_count, Type ret, ASTNode **body, int body_count) {
    LambdaNode *n = calloc(1, sizeof(LambdaNode));
    n->base.type = NODE_LAMBDA;
    zero_resolved_type(&n->base);
    ast_stamp(&n->base);
    n->params = params; n->param_count = param_count;
    n->ret = ret;
    n->body = body; n->body_count = body_count;
    n->heap = 1;
    return n;
}

static void walk_list(ASTNode **l, int n, void (*v)(ASTNode *, void *), void *ud) {
    for (int i = 0; i < n; i++) ast_walk(l[i], v, ud);
}

void ast_walk(ASTNode *n, void (*v)(ASTNode *, void *), void *ud) {
    if (!n) return;
    v(n, ud);
    switch (n->type) {
    case NODE_VAR_DECL:      ast_walk(((VarDeclNode *)n)->initializer, v, ud); break;
    case NODE_RETURN:        ast_walk(((ReturnNode *)n)->value, v, ud); break;
    case NODE_BINARY_OP:     ast_walk(((BinaryOpNode *)n)->left, v, ud); ast_walk(((BinaryOpNode *)n)->right, v, ud); break;
    case NODE_UNARY_OP:      ast_walk(((UnaryOpNode *)n)->operand, v, ud); break;
    case NODE_MEMBER_ACCESS: ast_walk(((MemberAccessNode *)n)->object, v, ud); break;
    case NODE_MEMBER_ASSIGN: ast_walk(((MemberAssignNode *)n)->object, v, ud); ast_walk(((MemberAssignNode *)n)->value, v, ud); break;
    case NODE_METHOD_CALL:   ast_walk(((MethodCallNode *)n)->object, v, ud); walk_list(((MethodCallNode *)n)->args, ((MethodCallNode *)n)->arg_count, v, ud); break;
    case NODE_FUNC_CALL:     walk_list(((FuncCallNode *)n)->args, ((FuncCallNode *)n)->arg_count, v, ud); break;
    case NODE_NEW:           walk_list(((NewNode *)n)->args, ((NewNode *)n)->arg_count, v, ud); break;
    case NODE_IF: {
        IfNode *x = (IfNode *)n;
        ast_walk(x->condition, v, ud); walk_list(x->then_body, x->then_count, v, ud); walk_list(x->else_body, x->else_count, v, ud);
        break;
    }
    case NODE_WHILE:  ast_walk(((WhileNode *)n)->condition, v, ud); walk_list(((WhileNode *)n)->body, ((WhileNode *)n)->body_count, v, ud); break;
    case NODE_FOR: {
        ForNode *x = (ForNode *)n;
        ast_walk(x->init, v, ud); ast_walk(x->condition, v, ud); ast_walk(x->post, v, ud); walk_list(x->body, x->body_count, v, ud);
        break;
    }
    case NODE_FOR_IN: ast_walk(((ForInNode *)n)->collection, v, ud); walk_list(((ForInNode *)n)->body, ((ForInNode *)n)->body_count, v, ud); break;
    case NODE_ASSIGN:          ast_walk(((AssignNode *)n)->value, v, ud); break;
    case NODE_COMPOUND_ASSIGN: ast_walk(((CompoundAssignNode *)n)->value, v, ud); break;
    case NODE_ARRAY_LITERAL:   walk_list(((ArrayLiteralNode *)n)->elements, ((ArrayLiteralNode *)n)->elem_count, v, ud); break;
    case NODE_INDEX:           ast_walk(((IndexNode *)n)->object, v, ud); ast_walk(((IndexNode *)n)->index, v, ud); break;
    case NODE_INDEX_ASSIGN: {
        IndexAssignNode *x = (IndexAssignNode *)n;
        ast_walk(x->object, v, ud); ast_walk(x->index, v, ud); ast_walk(x->value, v, ud);
        break;
    }
    case NODE_UNSAFE: walk_list(((UnsafeBlockNode *)n)->body, ((UnsafeBlockNode *)n)->body_count, v, ud); break;
    case NODE_DEFER:  walk_list(((DeferNode *)n)->body, ((DeferNode *)n)->body_count, v, ud); break;
    case NODE_SWITCH: {
        SwitchNode *x = (SwitchNode *)n;
        ast_walk(x->subject, v, ud);
        for (int i = 0; i < x->case_count; i++) ast_walk((ASTNode *)x->cases[i], v, ud);
        break;
    }
    case NODE_CASE: ast_walk(((SwitchCaseNode *)n)->value, v, ud); walk_list(((SwitchCaseNode *)n)->body, ((SwitchCaseNode *)n)->body_count, v, ud); break;
    case NODE_STRUCT_LITERAL: walk_list(((StructLiteralNode *)n)->field_values, ((StructLiteralNode *)n)->field_count, v, ud); break;
    case NODE_TERNARY: {
        TernaryNode *x = (TernaryNode *)n;
        ast_walk(x->cond, v, ud); ast_walk(x->then_expr, v, ud); ast_walk(x->else_expr, v, ud);
        break;
    }
    case NODE_TUPLE:  walk_list(((TupleNode *)n)->elems, ((TupleNode *)n)->elem_count, v, ud); break;
    case NODE_TRY:    ast_walk(((TryNode *)n)->operand, v, ud); break;
    case NODE_SPLICE: walk_list(((SpliceNode *)n)->items, ((SpliceNode *)n)->count, v, ud); break;
    case NODE_LAMBDA: walk_list(((LambdaNode *)n)->params, ((LambdaNode *)n)->param_count, v, ud);
                      walk_list(((LambdaNode *)n)->body, ((LambdaNode *)n)->body_count, v, ud); break;
    default: break;
    }
}

FieldNode *make_field(Type field_type, char *name, int is_public) {
    FieldNode *n = malloc(sizeof(FieldNode));
    n->base.type = NODE_FIELD;
    zero_resolved_type(&n->base);
    n->field_type = field_type; n->name = strdup(name); n->is_public = is_public;
    n->is_private = 0;
    return n;
}

LiteralNode *make_literal(char *value, int lit_type) {
    LiteralNode *n = malloc(sizeof(LiteralNode));
    n->base.type = NODE_LITERAL;
    zero_resolved_type(&n->base);
    n->value = strdup(value); n->lit_type = lit_type;
    return n;
}

IdentifierNode *make_identifier(char *name) {
    IdentifierNode *n = malloc(sizeof(IdentifierNode));
    n->base.type = NODE_IDENTIFIER;
    zero_resolved_type(&n->base);
    n->name = strdup(name);
    n->bound = NULL;
    return n;
}

ReturnNode *make_return(ASTNode *value) {
    ReturnNode *n = malloc(sizeof(ReturnNode));
    n->base.type = NODE_RETURN;
    zero_resolved_type(&n->base);
    n->value = value;
    return n;
}

IfNode *make_if(ASTNode *condition) {
    IfNode *n = malloc(sizeof(IfNode));
    n->base.type = NODE_IF;
    zero_resolved_type(&n->base);
    n->condition = condition;
    n->then_body = NULL; n->then_count = 0;
    n->else_body = NULL; n->else_count = 0;
    return n;
}

WhileNode *make_while(ASTNode *condition) {
    WhileNode *n = malloc(sizeof(WhileNode));
    n->base.type = NODE_WHILE;
    zero_resolved_type(&n->base);
    n->condition = condition;
    n->body = NULL; n->body_count = 0;
    return n;
}

ForNode *make_for(ASTNode *init, ASTNode *condition, ASTNode *post) {
    ForNode *n = malloc(sizeof(ForNode));
    n->base.type = NODE_FOR;
    zero_resolved_type(&n->base);
    n->init = init; n->condition = condition; n->post = post;
    n->body = NULL; n->body_count = 0;
    return n;
}

ForInNode *make_for_in(char *var_name, int use_ref, ASTNode *collection) {
    ForInNode *n = malloc(sizeof(ForInNode));
    n->base.type = NODE_FOR_IN;
    zero_resolved_type(&n->base);
    n->var_name = strdup(var_name);
    n->use_ref = use_ref;
    n->collection = collection;
    n->body = NULL; n->body_count = 0;
    return n;
}

VarDeclNode *make_var_decl(Type type, char *name, ASTNode *init) {
    VarDeclNode *n = malloc(sizeof(VarDeclNode));
    n->base.type = NODE_VAR_DECL;
    zero_resolved_type(&n->base);
    n->var_type = type; n->var_name = strdup(name); n->initializer = init;
    return n;
}

AssignNode *make_assign(char *name, ASTNode *value) {
    AssignNode *n = malloc(sizeof(AssignNode));
    n->base.type = NODE_ASSIGN;
    zero_resolved_type(&n->base);
    n->var_name = strdup(name); n->value = value;
    return n;
}

CompoundAssignNode *make_compound_assign(char *op, char *name, ASTNode *value) {
    CompoundAssignNode *n = malloc(sizeof(CompoundAssignNode));
    n->base.type = NODE_COMPOUND_ASSIGN;
    zero_resolved_type(&n->base);
    n->op = strdup(op); n->var_name = strdup(name); n->value = value; n->overload = NULL;
    return n;
}

TernaryNode *make_ternary(ASTNode *cond, ASTNode *then_expr, ASTNode *else_expr) {
    TernaryNode *n = malloc(sizeof(TernaryNode));
    n->base.type = NODE_TERNARY;
    zero_resolved_type(&n->base);
    n->cond = cond; n->then_expr = then_expr; n->else_expr = else_expr;
    return n;
}

BinaryOpNode *make_binary_op(char *op, ASTNode *left, ASTNode *right) {
    BinaryOpNode *n = malloc(sizeof(BinaryOpNode));
    n->base.type = NODE_BINARY_OP;
    zero_resolved_type(&n->base);
    n->op = strdup(op); n->left = left; n->right = right; n->overload = NULL;
    return n;
}

UnaryOpNode *make_unary_op(char *op, ASTNode *operand, int postfix) {
    UnaryOpNode *n = malloc(sizeof(UnaryOpNode));
    n->base.type = NODE_UNARY_OP;
    zero_resolved_type(&n->base);
    n->op = strdup(op); n->operand = operand; n->postfix = postfix; n->overload = NULL;
    return n;
}

CppIncludeNode *make_cpp_include(char *header) {
    CppIncludeNode *n = malloc(sizeof(CppIncludeNode));
    n->base.type = NODE_CPP_INCLUDE;
    zero_resolved_type(&n->base);
    n->header = strdup(header);
    return n;
}

MemberAccessNode *make_member_access(ASTNode *obj, char *member) {
    MemberAccessNode *n = malloc(sizeof(MemberAccessNode));
    n->base.type = NODE_MEMBER_ACCESS;
    zero_resolved_type(&n->base);
    n->object = obj; n->member = strdup(member);
    return n;
}

MemberAssignNode *make_member_assign(ASTNode *obj, char *member, ASTNode *value) {
    MemberAssignNode *n = malloc(sizeof(MemberAssignNode));
    n->base.type = NODE_MEMBER_ASSIGN;
    zero_resolved_type(&n->base);
    n->object = obj; n->member = strdup(member); n->value = value;
    return n;
}

MethodCallNode *make_method_call(ASTNode *obj, char *method) {
    MethodCallNode *n = malloc(sizeof(MethodCallNode));
    n->base.type = NODE_METHOD_CALL;
    zero_resolved_type(&n->base);
    n->object = obj; n->method = strdup(method);
    n->args = NULL; n->arg_count = 0;
    n->is_ufcs = 0;
    n->type_args = NULL; n->type_arg_count = 0;
    n->field_fn_type = NULL;
    return n;
}

FuncCallNode *make_func_call(char *name) {
    FuncCallNode *n = malloc(sizeof(FuncCallNode));
    n->base.type = NODE_FUNC_CALL;
    zero_resolved_type(&n->base);
    n->name = strdup(name);
    n->args = NULL; n->arg_count = 0;
    n->is_indirect = 0;
    n->implicit_self = 0;
    n->callee_type = NULL; n->type_args = NULL; n->type_arg_count = 0;
    return n;
}

NewNode *make_new(char *class_name) {
    NewNode *n = malloc(sizeof(NewNode));
    n->base.type = NODE_NEW;
    zero_resolved_type(&n->base);
    n->class_name = strdup(class_name);
    n->args = NULL; n->arg_count = 0;
    n->type_args = NULL; n->type_arg_count = 0;
    return n;
}

BreakNode *make_break() {
    BreakNode *n = malloc(sizeof(BreakNode));
    n->base.type = NODE_BREAK;
    zero_resolved_type(&n->base);
    return n;
}

UnsafeBlockNode *make_unsafe_block(ASTNode **body, int body_count) {
    UnsafeBlockNode *n = malloc(sizeof(UnsafeBlockNode));
    n->base.type = NODE_UNSAFE;
    zero_resolved_type(&n->base);
    n->body       = body;
    n->body_count = body_count;
    return n;
}

DeferNode *make_defer(ASTNode **body, int body_count) {
    DeferNode *n = calloc(1, sizeof(DeferNode));
    n->base.type = NODE_DEFER;
    zero_resolved_type(&n->base);
    n->body       = body;
    n->body_count = body_count;
    return n;
}

ContinueNode *make_continue() {
    ContinueNode *n = malloc(sizeof(ContinueNode));
    n->base.type = NODE_CONTINUE;
    zero_resolved_type(&n->base);
    return n;
}

Type make_simple_type(char *name, int nullable) {
    Type t;
    t.kind = TYPE_SIMPLE;
    t.name = name ? strdup(name) : NULL;
    t.nullable = nullable;
    t.elem_types = NULL;
    t.elem_type_count = 0;
    t.is_any = 0;
    t.fixed_size = 0;
    t.is_fn = 0; t.fn_ret = NULL; t.type_args = NULL; t.type_arg_count = 0;
    return t;
}

/* Every make_* constructor funnels through here, which makes it the one place
   to stamp source position onto a node. Reading the lexer's yylineno at
   construction time is approximate (a node is built when its rule reduces, so
   a multi-line construct reports its LAST line) but it is vastly better than
   what the frontend had before: no line info at all, which is why compiler
   diagnostics all came out as "file:0:" and why the LSP had to maintain a
   whole separate AST just to carry positions. */
extern int yylineno;

/* Span of the grammar rule currently being reduced, recorded by parser.y's
   YYLLOC_DEFAULT just before each rule's action runs. Every node built inside
   an action is therefore stamped with the exact source range of the construct
   it represents (a function: from its return type to its closing brace). */
int g_loc_l1 = 0, g_loc_c1 = 0, g_loc_l2 = 0, g_loc_c2 = 0;

void ast_stamp(ASTNode *n) { zero_resolved_type(n); }

static void zero_resolved_type(ASTNode *n) {
    n->resolved_type.kind = TYPE_SIMPLE;
    n->resolved_type.nullable = 0;
    n->resolved_type.name = NULL;
    n->resolved_type.elem_types = NULL;
    n->resolved_type.elem_type_count = 0;
    n->resolved_type.is_any = 0;
    n->resolved_type.fixed_size = 0;
    n->resolved_type.is_fn = 0; n->resolved_type.fn_ret = NULL; n->resolved_type.type_args = NULL; n->resolved_type.type_arg_count = 0;
    if (g_loc_l1 > 0) {
        n->line = g_loc_l1; n->col = g_loc_c1;
        n->end_line = g_loc_l2; n->end_col = g_loc_c2;
    } else {
        n->line = yylineno; n->col = 0; n->end_line = yylineno; n->end_col = 0;
    }
    n->from_include = 0;
}

Type make_array_type(Type elem, int fixed_size) {
    Type t;
    t.kind = TYPE_ARRAY;
    t.name = NULL;
    t.nullable = 0;
    t.elem_types = malloc(sizeof(Type));
    t.elem_types[0] = elem;
    t.elem_type_count = 1;
    t.is_any = 0;
    t.fixed_size = fixed_size;
    t.is_fn = 0; t.fn_ret = NULL; t.type_args = NULL; t.type_arg_count = 0;
    return t;
}

Type make_multi_type(Type *elems, int count, int is_any, int fixed_size) {
    Type t;
    t.kind = TYPE_MULTI;
    t.name = NULL;
    t.nullable = 0;
    t.is_any = is_any;
    t.fixed_size = fixed_size;
    t.is_fn = 0; t.fn_ret = NULL; t.type_args = NULL; t.type_arg_count = 0;
    if (elems && count > 0) {
        t.elem_types = malloc(count * sizeof(Type));
        for (int i = 0; i < count; i++) t.elem_types[i] = elems[i];
        t.elem_type_count = count;
    } else {
        t.elem_types = NULL;
        t.elem_type_count = 0;
    }
    return t;
}

SwitchCaseNode *make_switch_case(ASTNode *value, int is_default) {
    SwitchCaseNode *n = malloc(sizeof(SwitchCaseNode));
    n->base.type = NODE_CASE;
    zero_resolved_type(&n->base);
    n->value = value;
    n->is_default = is_default;
    n->body = NULL;
    n->body_count = 0;
    return n;
}

SwitchNode *make_switch(ASTNode *subject) {
    SwitchNode *n = malloc(sizeof(SwitchNode));
    n->base.type = NODE_SWITCH;
    zero_resolved_type(&n->base);
    n->subject = subject;
    n->cases = NULL;
    n->case_count = 0;
    return n;
}

ArrayLiteralNode *make_array_literal(ASTNode **elems, int count) {
    ArrayLiteralNode *n = malloc(sizeof(ArrayLiteralNode));
    n->base.type = NODE_ARRAY_LITERAL;
    zero_resolved_type(&n->base);
    n->elem_count = count;
    if (count > 0) {
        n->elements = malloc(count * sizeof(ASTNode *));
        for (int i = 0; i < count; i++) n->elements[i] = elems[i];
    } else {
        n->elements = NULL;
    }
    return n;
}

IndexNode *make_index(ASTNode *object, ASTNode *index) {
    IndexNode *n = malloc(sizeof(IndexNode));
    n->base.type = NODE_INDEX;
    zero_resolved_type(&n->base);
    n->object = object;
    n->index = index;
    return n;
}

IndexAssignNode *make_index_assign(ASTNode *object, ASTNode *index, ASTNode *value) {
    IndexAssignNode *n = malloc(sizeof(IndexAssignNode));
    n->base.type = NODE_INDEX_ASSIGN;
    zero_resolved_type(&n->base);
    n->object = object;
    n->index = index;
    n->value = value;
    return n;
}

Type make_fn_type(Type *params, int count, Type ret) {
    Type t = make_simple_type("usize", 0);
    t.is_fn = 1;
    if (count > 0) {
        t.elem_types = malloc(count * sizeof(Type));
        for (int i = 0; i < count; i++) t.elem_types[i] = params[i];
        t.elem_type_count = count;
    }
    t.fn_ret = malloc(sizeof(Type));
    *t.fn_ret = ret;
    return t;
}

Type make_ref_type(Type inner) {
    Type t; t.kind=TYPE_REF; t.name=NULL; t.nullable=0; t.is_any=0; t.fixed_size=0; t.is_fn=0; t.fn_ret=NULL; t.type_args=NULL; t.type_arg_count=0;
    t.elem_types=malloc(sizeof(Type)); t.elem_types[0]=inner; t.elem_type_count=1;
    return t;
}
Type make_rawptr_type(Type inner) {
    Type t; t.kind=TYPE_RAWPTR; t.name=NULL; t.nullable=0; t.is_any=0; t.fixed_size=0; t.is_fn=0; t.fn_ret=NULL; t.type_args=NULL; t.type_arg_count=0;
    t.elem_types=malloc(sizeof(Type)); t.elem_types[0]=inner; t.elem_type_count=1;
    return t;
}

ModuleNode *make_module(char *name) {
    ModuleNode *n = malloc(sizeof(ModuleNode));
    n->base.type = NODE_MODULE;
    n->base.resolved_type.kind = TYPE_SIMPLE;
    n->base.resolved_type.nullable = 0;
    n->base.resolved_type.name = NULL;
    n->base.resolved_type.elem_types = NULL;
    n->base.resolved_type.elem_type_count = 0;
    n->base.resolved_type.is_any = 0;
    n->base.resolved_type.fixed_size = 0;
    n->base.resolved_type.is_fn = 0; n->base.resolved_type.fn_ret = NULL; n->base.resolved_type.type_args = NULL; n->base.resolved_type.type_arg_count = 0;
    ast_stamp(&n->base);
    n->name = strdup(name);
    n->funcs = NULL;
    n->func_count = 0;
    n->func_is_public = NULL;
    n->statics = NULL;
    n->static_count = 0;
    return n;
}

/* ── struct layout ──────────────────────────────────────────────────────────
 * See the contract in ast.h. This is the single source of truth for offsets;
 * lower.c and ir_to_mir.c both call in here rather than each doing their own
 * arithmetic, because two passes disagreeing about a field offset produces
 * silent memory corruption rather than any kind of error.
 */

static ClassNode *ast_find_class(ClassNode **classes, int class_count,
                                 const char *name) {
    if (!classes || !name) return NULL;
    for (int i = 0; i < class_count; i++)
        if (classes[i] && classes[i]->name && strcmp(classes[i]->name, name) == 0)
            return classes[i];
    return NULL;
}

/* Width of a primitive type name. Anything unrecognized is pointer-width. */
static int ast_prim_width(const char *name) {
    if (!name) return 8;
    /* NOTE: `bool` is deliberately NOT 1 byte here. Hylian stores bools as 0/1
       in a full 8-byte slot (type_name_to_mir() in ir_to_mir.c maps bool ->
       MIR_I64), so a bool field is written with an 8-byte store. If the layout
       handed it 1 byte, that store would run over the following 7 bytes and
       silently corrupt whichever field came next. The two must agree. */
    if (strcmp(name, "int8")  == 0 || strcmp(name, "uint8")  == 0) return 1;
    if (strcmp(name, "int16") == 0 || strcmp(name, "uint16") == 0) return 2;
    if (strcmp(name, "int32") == 0 || strcmp(name, "uint32") == 0 ||
        strcmp(name, "float32") == 0) return 4;
    return 8;
}

int ast_field_byte_width(ClassNode **classes, int class_count, FieldNode *f) {
    if (!f) return 8;

    const char *elem_name;
    int is_fixed_array = (f->field_type.kind == TYPE_ARRAY &&
                          f->field_type.fixed_size > 0);

    if (is_fixed_array && f->field_type.elem_type_count > 0 && f->field_type.elem_types)
        elem_name = f->field_type.elem_types[0].name;
    else
        elem_name = f->field_type.name ? f->field_type.name : "int";

    int width = ast_prim_width(elem_name);

    /* A field whose type is another class contributes that class's full size,
       not a pointer — stack structs are stored inline. */
    ClassNode *nested = ast_find_class(classes, class_count, elem_name);
    if (nested) width = ast_class_byte_size(classes, class_count, elem_name);

    if (is_fixed_array) return width * f->field_type.fixed_size;
    return width;
}

/* Layout follows C: each field sits at a multiple of its alignment and the size
   is a multiple of the largest one, so structs can be shared with C as they are.
   `packed` removes the padding. */
static int field_align(ClassNode **classes, int class_count, FieldNode *f, int depth) {
    const char *en = f->field_type.name ? f->field_type.name : "int";
    if (f->field_type.kind == TYPE_ARRAY && f->field_type.fixed_size > 0 &&
        f->field_type.elem_type_count > 0 && f->field_type.elem_types)
        en = f->field_type.elem_types[0].name;
    ClassNode *nested = ast_find_class(classes, class_count, en);
    if (!nested) return ast_prim_width(en);
    int al = 1;
    if (nested->is_packed || depth > 8) return al;
    for (int i = 0; i < nested->field_count; i++) {
        if (!nested->fields[i]) continue;
        int a = field_align(classes, class_count, nested->fields[i], depth + 1);
        if (a > al) al = a;
    }
    return al;
}

static int round_to(int n, int al) { return al > 1 ? (n + al - 1) / al * al : n; }

/* Walks the fields; returns `field`'s offset, or the whole size when field is NULL
   (-1 if there is no such field). */
static int class_layout(ClassNode **classes, int class_count, ClassNode *cn,
                        const char *field, FieldNode **found) {
    int end = 0, max_al = 1;
    for (int i = 0; i < cn->field_count; i++) {
        FieldNode *f = cn->fields[i];
        if (!f) continue;
        int w = ast_field_byte_width(classes, class_count, f);
        int al = cn->is_packed ? 1 : field_align(classes, class_count, f, 0);
        int off = cn->is_union ? 0 : round_to(end, al);
        if (field && f->name && strcmp(f->name, field) == 0) {
            if (found) *found = f;
            return off;
        }
        if (al > max_al) max_al = al;
        if (off + w > end) end = off + w;
    }
    if (field) return -1;
    return end ? round_to(end, max_al) : 8;
}

int ast_class_byte_size(ClassNode **classes, int class_count, const char *name) {
    ClassNode *cn = ast_find_class(classes, class_count, name);
    if (!cn) return 8;
    return class_layout(classes, class_count, cn, NULL, NULL);
}

int ast_field_offset(ClassNode **classes, int class_count,
                     const char *cls, const char *field,
                     int *out_width, const char **out_type_name) {
    if (out_width)     *out_width = 8;
    if (out_type_name) *out_type_name = NULL;

    ClassNode *cn = ast_find_class(classes, class_count, cls);
    if (!cn || !field) return -1;

    FieldNode *f = NULL;
    int off = class_layout(classes, class_count, cn, field, &f);
    if (off < 0) return -1;
    if (out_width) {
        /* A fixed-size array field is addressed as a whole block, so report
           pointer width rather than the block's total size — callers load its
           base address, not its contents. */
        if (f->field_type.kind == TYPE_ARRAY && f->field_type.fixed_size > 0)
            *out_width = 8;
        else
            *out_width = ast_field_byte_width(classes, class_count, f);
    }
    if (out_type_name)
        *out_type_name = f->field_type.name;
    return off;
}

/* SysV x86-64 classification of a flat by-value struct, for calling C.
   Returns an aggregate descriptor - (C size << 2) | sse mask, bit k set when
   eightbyte k holds only float/double fields (passed in an xmm register
   rather than a general one) - or 0 when the struct has nested structs, arrays,
   unions or padding, which go through ast_c_layout instead.
   Structs over 16 bytes are MEMORY class: the mask is unused. */
int ast_sysv_aggregate(ClassNode **classes, int class_count, const char *name) {
    ClassNode *cn = ast_find_class(classes, class_count, name);
    if (!cn || cn->has_ctor || cn->is_union || cn->field_count == 0) return 0;
    int off = 0, mask = 0, seen_int = 0;
    for (int i = 0; i < cn->field_count; i++) {
        FieldNode *f = cn->fields[i];
        if (!f || f->field_type.kind == TYPE_ARRAY) return 0;
        const char *tn = f->field_type.name ? f->field_type.name : "int";
        if (ast_find_class(classes, class_count, tn)) return 0;
        int w = ast_prim_width(tn);
        if (w <= 0 || off % w != 0) return 0; /* would need padding */
        int is_float = !strcmp(tn, "float") || !strcmp(tn, "double") ||
                       !strcmp(tn, "float32") || !strcmp(tn, "float64");
        int eb = off / 8;
        if (eb < 2) {
            if (is_float) { if (!(seen_int & (1 << eb))) mask |= 1 << eb; }
            else          { seen_int |= 1 << eb; mask &= ~(1 << eb); }
        }
        off += w;
    }
    if (off == 0) return 0;
    return (off << 2) | (off > 16 ? 0 : mask);
}

static int c_field_elem(FieldNode *f, const char **name) {
    int fixed = f->field_type.kind == TYPE_ARRAY && f->field_type.fixed_size > 0;
    if (fixed && f->field_type.elem_type_count > 0 && f->field_type.elem_types)
        *name = f->field_type.elem_types[0].name;
    else
        *name = f->field_type.name ? f->field_type.name : "int";
    return fixed ? f->field_type.fixed_size : 1;
}

static int c_align_of(ClassNode **classes, int class_count, ClassNode *cn, int depth) {
    int al = 1;
    if (depth > 8) return al;
    for (int i = 0; i < cn->field_count; i++) {
        FieldNode *f = cn->fields[i];
        if (!f) continue;
        const char *en;
        c_field_elem(f, &en);
        ClassNode *nested = ast_find_class(classes, class_count, en);
        int a = nested ? c_align_of(classes, class_count, nested, depth + 1) : ast_prim_width(en);
        if (a > al) al = a;
    }
    return al;
}

/* appends cn's leaves; hbase/cbase are where it starts in each layout.
   Returns its C size (before tail padding), or -1 if it doesn't fit. */
static int c_walk(ClassNode **classes, int class_count, ClassNode *cn, int hbase, int cbase,
                  CLeaf *out, int max, int *n, int depth) {
    if (depth > 8) return -1;
    int hoff = hbase, coff = cbase, end = cbase;
    for (int i = 0; i < cn->field_count; i++) {
        FieldNode *f = cn->fields[i];
        if (!f) continue;
        const char *en;
        int count = c_field_elem(f, &en);
        ClassNode *nested = ast_find_class(classes, class_count, en);
        if (cn->is_union) coff = cbase;
        hoff = hbase + ast_field_offset(classes, class_count, cn->name, f->name, NULL, NULL);
        for (int k = 0; k < count; k++) {
            if (nested && !nested->has_ctor && nested->field_count > 0) {
                int al = c_align_of(classes, class_count, nested, depth + 1);
                coff = (coff + al - 1) / al * al;
                int sz = c_walk(classes, class_count, nested, hoff, coff, out, max, n, depth + 1);
                if (sz < 0) return -1;
                sz = (sz - coff + al - 1) / al * al;
                coff += sz;
                hoff += ast_class_byte_size(classes, class_count, en);
            } else {
                int w = ast_prim_width(en);
                coff = (coff + w - 1) / w * w;
                if (*n >= max) return -1;
                int is_float = !cn->is_union && (!strcmp(en, "float") || !strcmp(en, "double") ||
                               !strcmp(en, "float32") || !strcmp(en, "float64"));
                out[(*n)++] = (CLeaf){ hoff, coff, w, is_float };
                hoff += w; coff += w;
            }
            if (coff > end) end = coff;
        }
    }
    return end;
}

int ast_c_layout(ClassNode **classes, int class_count, const char *name,
                 CLeaf *out, int max, int *csize, int *desc) {
    ClassNode *cn = ast_find_class(classes, class_count, name);
    if (!cn || cn->has_ctor || cn->field_count == 0) return 0;
    int n = 0;
    int end = c_walk(classes, class_count, cn, 0, 0, out, max, &n, 0);
    if (end <= 0 || n == 0) return 0;
    int al = c_align_of(classes, class_count, cn, 0);
    int size = (end + al - 1) / al * al;
    int mask = 0, seen_int = 0;
    for (int i = 0; i < n; i++) {
        int eb = out[i].c_off / 8;
        if (eb >= 2) continue;
        if (out[i].is_float) { if (!(seen_int & (1 << eb))) mask |= 1 << eb; }
        else                 { seen_int |= 1 << eb; mask &= ~(1 << eb); }
    }
    *csize = size;
    *desc = (size << 2) | (size > 16 ? 0 : mask);
    return n;
}

int ast_is_class(ClassNode **classes, int class_count, const char *name) {
    return ast_find_class(classes, class_count, name) != NULL;
}

/* Is `name` a BY-VALUE aggregate — something whose bytes live inline in a
   stack slot, so a variable of that type is addressed rather than loaded?
 *
 * Three things disqualify a class:
 *   - it has a constructor: it's made with `new`, so the local holds a pointer;
 *   - it has no fields: an interface-only declaration (`class Error { fn
 *     message() -> str }` in a .hyi) is an opaque HANDLE, and its values are
 *     pointers into the runtime. Treating it as by-value made `e.message()`
 *     pass the address of the slot holding the pointer instead of the pointer;
 *   - it isn't a declared class at all (str, ptr, int, an unknown name).
 */
int ast_is_value_aggregate(ClassNode **classes, int class_count, const char *name) {
    ClassNode *cn = ast_find_class(classes, class_count, name);
    if (!cn) return 0;
    if (cn->has_ctor) return 0;
    if (cn->field_count == 0) return 0;
    return 1;
}

int ast_class_has_ctor(ClassNode **classes, int class_count, const char *name) {
    ClassNode *cn = ast_find_class(classes, class_count, name);
    return cn ? cn->has_ctor : 0;
}


TupleNode *make_tuple(ASTNode **elems, int count) {
    TupleNode *n = calloc(1, sizeof(TupleNode));
    n->base.type = NODE_TUPLE;
    zero_resolved_type(&n->base);
    n->elems = elems; n->elem_count = count;
    return n;
}

TryNode *make_try(ASTNode *operand) {
    TryNode *n = calloc(1, sizeof(TryNode));
    n->base.type = NODE_TRY;
    zero_resolved_type(&n->base);
    n->operand = operand;
    return n;
}

SpliceNode *make_splice(ASTNode **items, int count) {
    SpliceNode *n = calloc(1, sizeof(SpliceNode));
    n->base.type = NODE_SPLICE;
    zero_resolved_type(&n->base);
    n->items = items; n->count = count;
    return n;
}
