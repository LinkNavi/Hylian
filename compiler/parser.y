%{
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "ast.h"
#include "diag.h"
#include "mono.h"

extern int yylex();
extern int yylineno;

/* Record the span of the rule being reduced (see ast.c) in addition to
   computing @$ the usual way. */
extern int g_loc_l1, g_loc_c1, g_loc_l2, g_loc_c2;
#define YYLLOC_DEFAULT(Current, Rhs, N)                                        \
    do {                                                                        \
        if (N) {                                                                \
            (Current).first_line   = YYRHSLOC(Rhs, 1).first_line;               \
            (Current).first_column = YYRHSLOC(Rhs, 1).first_column;             \
            (Current).last_line    = YYRHSLOC(Rhs, N).last_line;                \
            (Current).last_column  = YYRHSLOC(Rhs, N).last_column;              \
        } else {                                                                \
            (Current).first_line   = (Current).last_line   = YYRHSLOC(Rhs, 0).last_line;   \
            (Current).first_column = (Current).last_column = YYRHSLOC(Rhs, 0).last_column; \
        }                                                                       \
        g_loc_l1 = (Current).first_line;  g_loc_c1 = (Current).first_column;    \
        g_loc_l2 = (Current).last_line;   g_loc_c2 = (Current).last_column;     \
    } while (0)

/* Set this to the current source file path before calling yyparse() */
const char *current_parse_file = "<unknown>";
const char *current_compile_target = "linux";

/* Set by an `@section("name")` attribute, consumed by the very next
   static_var_decl reduction and cleared immediately after. A file-scope
   "pending attribute" global rather than a real nonterminal wrapping every
   static_var_decl production, so this doesn't have to be threaded through
   (and doesn't risk new conflicts in) that already-combinatorial rule set —
   same style as current_parse_file/current_compile_target above. */
static char *pending_section = NULL;

/* ── type aliases ─────────────────────────────────────────────────────────────
   `typedef <type> Name;` records an alias here; every later mention of the
   identifier `Name` in type position resolves to the aliased type at parse
   time (so nothing past the parser needs to know aliases exist). A few
   C-style spellings are built in, mapped onto the sized types the backend
   already understands. */
typedef struct { char *name; Type type; } TypeAlias;
static TypeAlias *type_aliases = NULL;
static int type_alias_count = 0;

static const char *builtin_type_alias(const char *n) {
    static const char *map[][2] = {
        {"char","uint8"},{"byte","uint8"},{"u8","uint8"},{"u16","uint16"},
        {"u32","uint32"},{"u64","uint64"},{"i8","int8"},{"i16","int16"},
        {"i32","int32"},{"i64","int64"},{"short","int16"},{"ushort","uint16"},
        {"uint","uint64"},{"long","int64"},{"ulong","uint64"},
        {"size_t","usize"},{"ssize_t","isize"},{"uintptr","usize"},
        {NULL,NULL}
    };
    for (int i = 0; map[i][0]; i++)
        if (strcmp(n, map[i][0]) == 0) return map[i][1];
    return NULL;
}

static Type resolve_type_name(char *name) {
    for (int i = type_alias_count - 1; i >= 0; i--)
        if (strcmp(type_aliases[i].name, name) == 0) return type_aliases[i].type;
    const char *b = builtin_type_alias(name);
    if (b) return make_simple_type((char *)b, 0);
    return make_simple_type(name, 0);
}

static void add_type_alias(char *name, Type t) {
    type_aliases = realloc(type_aliases, (type_alias_count + 1) * sizeof(TypeAlias));
    type_aliases[type_alias_count].name = strdup(name);
    type_aliases[type_alias_count].type = t;
    type_alias_count++;
}

/* `do { body } while (cond);` has no node of its own: it is rewritten as
       bool __do_N = true;
       while (__do_N || cond) { __do_N = false; body }
   so `continue` (which re-tests the loop condition) still runs `cond`, and
   `break` works, exactly as in C. */
static int do_while_counter = 0;

/* Bison names tokens like RPAREN and IDENTIFIER; people think in `)` and
   "an identifier". Turn one token name into something readable. */
static const char *tok_display(const char *name, char *buf, size_t n) {
    static const struct { const char *tok, *shown; } tbl[] = {
        {"LBRACE","'{'"},{"RBRACE","'}'"},{"LPAREN","'('"},{"RPAREN","')'"},
        {"LBRACKET","'['"},{"RBRACKET","']'"},{"SEMICOLON","';'"},{"COMMA","','"},
        {"DOT","'.'"},{"QUESTION","'?'"},{"COLON","':'"},{"ASSIGN","'='"},
        {"DECLARE_ASSIGN","':='"},{"INC","'++'"},{"DEC","'--'"},
        {"PLUS_ASSIGN","'+='"},{"MINUS_ASSIGN","'-='"},{"STAR_ASSIGN","'*='"},
        {"SLASH_ASSIGN","'/='"},{"MOD_ASSIGN","'%='"},{"LSHIFT_ASSIGN","'<<='"},
        {"RSHIFT_ASSIGN","'>>='"},{"AND_ASSIGN","'&='"},{"OR_ASSIGN","'|='"},
        {"XOR_ASSIGN","'^='"},{"DOTDOT","'..'"},{"DOTDOTEQ","'..='"},
        {"AND","'&&'"},{"OR","'||'"},{"NOT","'!'"},{"GE","'>='"},{"LE","'<='"},
        {"EQ","'=='"},{"NE","'!='"},{"GT","'>'"},{"LT","'<'"},{"PLUS","'+'"},
        {"MINUS","'-'"},{"STAR","'*'"},{"SLASH","'/'"},{"MOD","'%'"},{"PIPE","'|'"},
        {"AMP","'&'"},{"TILDE","'~'"},{"LSHIFT","'<<'"},{"RSHIFT","'>>'"},
        {"XOR","'^'"},{"IDENTIFIER","an identifier"},{"NUMBER","a number"},
        {"FLOAT_LITERAL","a number"},{"STRING_LITERAL","a string"},
        {"INTERP_STRING","a string"},{"$end","end of file"},{"ASM_BLOCK","an asm block"},
        {"UNION_KW","'union'"},{"TRUE_LIT","'true'"},{"FALSE_LIT","'false'"},
        {"NIL","'nil'"},{"STRING","'str'"},{"ERROR","'Error'"},{"ANY_KW","'any'"},
        {"SIZE_OF","'sizeof'"},{"ADDROF_FN","'addrof_fn'"},{"SECTION_ATTR","'@section'"},
        {"UMINUS","'-'"},
        {NULL,NULL}
    };
    for (int i = 0; tbl[i].tok; i++)
        if (strcmp(name, tbl[i].tok) == 0) return tbl[i].shown;
    /* everything else is a keyword token: WHILE -> 'while' */
    size_t o = 0;
    if (o < n) buf[o++] = '\'';
    for (const char *p = name; *p && o + 2 < n; p++)
        buf[o++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p - 'A' + 'a') : *p;
    buf[o++] = '\'';
    buf[o] = '\0';
    return buf;
}

/* "syntax error, unexpected A, expecting B or C" ->
   "unexpected ')'; expected an identifier or ','" */
static void pretty_syntax_error(const char *s, char *out, size_t outsz) {
    const char *un = strstr(s, "unexpected ");
    if (!un) { snprintf(out, outsz, "%s", s); return; }
    un += 11;
    char tokname[64]; size_t k = 0;
    while (un[k] && un[k] != ',' && k + 1 < sizeof(tokname)) { tokname[k] = un[k]; k++; }
    tokname[k] = '\0';
    char tb[80];
    int n = snprintf(out, outsz, "unexpected %s", tok_display(tokname, tb, sizeof(tb)));
    const char *ex = strstr(un, "expecting ");
    if (!ex) return;
    ex += 10;
    /* split on " or " */
    char list[512]; snprintf(list, sizeof(list), "%s", ex);
    char *parts[8]; int np = 0;
    char *p = list;
    while (p && np < 8) {
        parts[np++] = p;
        char *nx = strstr(p, " or ");
        if (nx) { *nx = '\0'; p = nx + 4; } else p = NULL;
    }
    if (n < (int)outsz) n += snprintf(out + n, outsz - n, "; expected ");
    for (int i = 0; i < np && n < (int)outsz; i++) {
        char b2[80];
        n += snprintf(out + n, outsz - n, "%s%s", i == 0 ? "" : (i == np - 1 ? " or " : ", "),
                      tok_display(parts[i], b2, sizeof(b2)));
    }
}

extern int lex_tok_col, lex_tok_len, lex_tok_line, lex_tok_first;
extern int lex_prev_line, lex_prev_end_col, lex_prev_last;

void yyerror(const char *s) {
    /* Hint logic — inspect the Bison-generated message for common patterns */
    const char *hint = NULL;

    if (strstr(s, "unexpected '}'") || strstr(s, "unexpected RBRACE")) {
        hint = "check for a missing \033[1;36m;\033[0m before the closing \033[1;36m}\033[0m";
    } else if (strstr(s, "unexpected '{'") || strstr(s, "unexpected LBRACE")) {
        hint = "check for a missing \033[1;36m;\033[0m or mismatched braces";
    } else if (strstr(s, "unexpected IDENTIFIER")) {
        hint = "an identifier appeared where it wasn't expected — did you forget a \033[1;36m:\033[0m type annotation, a \033[1;36m,\033[0m, or a \033[1;36m;\033[0m?";
    } else if (strstr(s, "unexpected ';'") || strstr(s, "unexpected SEMICOLON")) {
        hint = "extra or misplaced \033[1;36m;\033[0m — check for an empty statement or a stray semicolon";
    } else if (strstr(s, "unexpected '('") || strstr(s, "unexpected LPAREN")) {
        hint = "unexpected \033[1;36m(\033[0m — did you forget the function name or a type annotation?";
    } else if (strstr(s, "unexpected ')'") || strstr(s, "unexpected RPAREN")) {
        hint = "unexpected \033[1;36m)\033[0m — check for mismatched parentheses or a missing argument";
    } else if (strstr(s, "unexpected ','") || strstr(s, "unexpected COMMA")) {
        hint = "unexpected \033[1;36m,\033[0m — check for a trailing comma or a missing expression";
    } else if (strstr(s, "unexpected $end") || strstr(s, "unexpected end of input") || strstr(s, "unexpected end of file")) {
        hint = "the file ended unexpectedly — check for unclosed \033[1;36m{\033[0m blocks or a missing \033[1;36m}\033[0m";
    } else if (strstr(s, "unexpected ASSIGN") || strstr(s, "unexpected '='")) {
        hint = "unexpected \033[1;36m=\033[0m — did you mean \033[1;36m:=\033[0m for declaration-assignment, or is a type missing?";
    } else if (strstr(s, "unexpected RETURN")) {
        hint = "misplaced \033[1;36mreturn\033[0m — is it outside a function body?";
    } else if (strstr(s, "unexpected IF") || strstr(s, "unexpected WHILE") || strstr(s, "unexpected FOR")) {
        hint = "control-flow keyword in an unexpected position — check surrounding braces and semicolons";
    } else if (strstr(s, "unexpected NEW")) {
        hint = "unexpected \033[1;36mnew\033[0m — did you forget an \033[1;36m=\033[0m or \033[1;36m:=\033[0m before it?";
    } else if (strstr(s, "unexpected CLASS")) {
        hint = "unexpected \033[1;36mclass\033[0m — class declarations must appear at the top level";
    } else if (strstr(s, "unexpected PIPE") || strstr(s, "unexpected '|'")) {
        hint = "unexpected \033[1;36m|\033[0m — pipe types are only valid inside \033[1;36mmulti<...>\033[0m";
    } else if (strstr(s, "unexpected NUMBER") || strstr(s, "unexpected STRING_LITERAL")) {
        hint = "a literal appeared where it wasn't expected — check for a missing operator or \033[1;36m;\033[0m";
    } else if (strstr(s, "syntax error")) {
        hint = "double-check the statement for missing semicolons, mismatched brackets, or incorrect type syntax";
    }

    char pretty[512];
    pretty_syntax_error(s, pretty, sizeof(pretty));
    char msg[600];
    if (strncmp(s, "syntax error", 12) == 0) snprintf(msg, sizeof(msg), "syntax error: %s", pretty);
    else                                     snprintf(msg, sizeof(msg), "%s", s);

    /* Routed through the shared sink rather than printed here directly, so the
       same parser can serve the CLI (colour on stderr) and the LSP (structured
       diagnostics with positions) - see diag.h. The lookahead token that
       tripped the parser is the one to underline. */
    /* `int y = 3` NEWLINE `return y;` - the parser only notices at the next
       line's first token, but the mistake is the missing `;` where the
       previous line ended (this is where clang points too). */
    int prev_ends_expr = lex_prev_last && (isalnum((unsigned char)lex_prev_last) || lex_prev_last == '_' ||
                         lex_prev_last == ')' || lex_prev_last == ']' || lex_prev_last == '"' || lex_prev_last == '\'');
    int starts_stmt = lex_tok_first && (isalpha((unsigned char)lex_tok_first) || lex_tok_first == '_' ||
                       lex_tok_first == '*' || lex_tok_first == '{');
    if (strncmp(s, "syntax error", 12) == 0 && lex_prev_line > 0 && lex_prev_line < lex_tok_line &&
        prev_ends_expr && starts_stmt && lex_tok_first != '{') {
        diag_set_span(1);
        diag_emit(DIAG_ERROR, current_parse_file, lex_prev_line, lex_prev_end_col, NULL,
                  "syntax error: expected ';' at the end of this statement");
        return;
    }
    diag_set_span(lex_tok_len);
    diag_emit(DIAG_ERROR, current_parse_file, lex_tok_line, lex_tok_col, hint, "%s", msg);
}


ProgramNode* root = NULL;

typedef struct NodeList {
    ASTNode** items;
    int count;
    int capacity;
} NodeList;

NodeList* list_new() {
    NodeList* l = malloc(sizeof(NodeList));
    l->items = NULL; l->count = 0; l->capacity = 0;
    return l;
}

void list_add(NodeList* l, ASTNode* node) {
    if (l->count >= l->capacity) {
        l->capacity = l->capacity == 0 ? 8 : l->capacity * 2;
        l->items = realloc(l->items, l->capacity * sizeof(ASTNode*));
    }
    l->items[l->count++] = node;
}

/* Move a parsed class/struct body into the ClassNode.
   Factored out because the class rules had six near-identical copies of this
   loop and the struct rules would have added six more; a body-handling bug
   fixed in one copy and not the others is exactly the kind of drift worth
   designing out. */
static void absorb_type_body(ClassNode *cls, void *body_ptr, int allow_ctor) {
    NodeList *body = (NodeList *)body_ptr;
    if (!body) return;
    for (int i = 0; i < body->count; i++) {
        ASTNode *m = body->items[i];
        if (!m) continue;
        if (m->type == NODE_FIELD) {
            cls->fields = realloc(cls->fields, (cls->field_count + 1) * sizeof(FieldNode *));
            cls->fields[cls->field_count++] = (FieldNode *)m;
        } else if (m->type == NODE_METHOD) {
            MethodNode *mn = (MethodNode *)m;
            int is_ctor = mn->return_type.name &&
                          strcmp(mn->return_type.name, "__ctor__") == 0;
            if (is_ctor && allow_ctor) {
                cls->ctor_params = mn->params; cls->ctor_param_count = mn->param_count;
                cls->ctor_body = mn->body;     cls->ctor_body_count = mn->body_count;
                cls->has_ctor = 1;
            } else if (is_ctor) {
                /* A struct is a value type: it is created by declaring it, not
                   by `new`, so there is no moment at which a constructor could
                   run. Say so rather than silently ignoring the body. */
                diag_emit(DIAG_ERROR, current_parse_file, yylineno, -1,
                          "structs are value types — use `class` if you need a constructor",
                          "struct '%s' cannot have a constructor", cls->name);
            } else {
                cls->methods = realloc(cls->methods, (cls->method_count + 1) * sizeof(MethodNode *));
                cls->methods[cls->method_count++] = mn;
            }
        }
    }
    free(body->items);
    free(body);
}


/* TypeList: a growable array of Type values for union_types */
typedef struct TypeList {
    Type *items;
    int count;
    int capacity;
} TypeList;

TypeList* typelist_new() {
    TypeList* l = malloc(sizeof(TypeList));
    l->items = NULL; l->count = 0; l->capacity = 0;
    return l;
}

void typelist_add(TypeList* l, Type t) {
    if (l->count >= l->capacity) {
        l->capacity = l->capacity == 0 ? 4 : l->capacity * 2;
        l->items = realloc(l->items, l->capacity * sizeof(Type));
    }
    l->items[l->count++] = t;
}

/* ── generics / tuples helpers ───────────────────────────────────────────── */

static void set_type_params(char ***out, int *count, void *list) {
    NodeList *l = (NodeList *)list;
    *out = malloc((l->count ? l->count : 1) * sizeof(char *));
    char **bounds = NULL;
    for (int i = 0; i < l->count; i++) {
        (*out)[i] = ((IdentifierNode *)l->items[i])->name;
        if (((IdentifierNode *)l->items[i])->bound) {
            if (!bounds) bounds = calloc(l->count, sizeof(char *));
            bounds[i] = ((IdentifierNode *)l->items[i])->bound;
        }
    }
    if (bounds) mono_set_bounds(*out, bounds);
    *count = l->count;
    free(l->items); free(l);
}

static Type generic_type(char *name, void *targs) {
    TypeList *tl = (TypeList *)targs;
    Type t = make_simple_type(name, 0);
    t.type_args = tl->items; t.type_arg_count = tl->count;
    free(tl);
    mono_note_use();
    return t;
}

static Type tuple_type_of(void *elems) {
    TypeList *tl = (TypeList *)elems;
    Type t = make_simple_type("__tuple", 0);
    t.type_args = tl->items; t.type_arg_count = tl->count;
    free(tl);
    mono_note_use();
    return t;
}

static FuncNode *build_func(Type ret, char *name, void *params, void *body) {
    FuncNode *f = make_func(ret, name);
    if (params) { NodeList *pl = (NodeList *)params; f->params = pl->items; f->param_count = pl->count; free(pl); }
    NodeList *sl = (NodeList *)body; f->body = sl->items; f->body_count = sl->count; free(sl);
    return f;
}

static MethodNode *build_method(Type ret, char *name, void *params, void *body) {
    MethodNode *m = make_method(ret, name);
    if (params) { NodeList *pl = (NodeList *)params; m->params = pl->items; m->param_count = pl->count; free(pl); }
    NodeList *sl = (NodeList *)body; m->body = sl->items; m->body_count = sl->count; free(sl);
    return m;
}

/* the class name a type spells, instantiating a generic one: `Box<int>` -> Box_of_int */
static char *type_class_name(Type *t) {
    if (t->type_arg_count > 0) { mono_request(t); return mono_mangle_type(t); }
    return t->name ? strdup(t->name) : strdup("");
}

static int destructure_counter = 0;
%}

%code requires { #include "ast.h" }

%locations
%define parse.error verbose

/* The two reduce/reduce conflicts are `Foo ? x ...` at the start of a
   statement, which is either a nullable-type declaration (`Foo? x = e;`) or
   a ternary expression statement (`c ? a : b;`). Bison picks the earlier rule
   (the declaration), which is what we want: a ternary is never useful as a
   bare statement, and inside any expression there is no ambiguity. (Bison
   only accepts %expect-rr for GLR parsers, so this stays a documented warning.) */

%union {
    char* str;
    long num;
    ASTNode* node;
    ProgramNode* program;
    ClassNode* class_node;
    EnumNode* enum_node;
    MethodNode* method_node;
    FuncNode* func_node;
    FieldNode* field_node;
    ModuleNode* module_node;
    Type type_node;
    void* node_list;
}

%token INCLUDE CLASS ENUM PUBLIC PRIVATE IF ELSE RETURN NEW NIL TRUE_LIT FALSE_LIT
%token WHILE FOR IN BREAK CONTINUE SWITCH CASE DEFAULT
%token UNSAFE CONST STATIC AMP
%token INT STRING ERROR BOOL
%token VOLATILE PACKED NAKED USIZE ISIZE UNION_KW STRUCT
%token TILDE LSHIFT RSHIFT XOR CAST SIZE_OF AS
%token MODULE
%token SECTION_ATTR
%token <str> ASM_BLOCK
%token LBRACE RBRACE LPAREN RPAREN LBRACKET RBRACKET SEMICOLON COMMA DOT QUESTION COLON
%token ASSIGN DECLARE_ASSIGN
%token INC DEC
%token PLUS_ASSIGN MINUS_ASSIGN STAR_ASSIGN SLASH_ASSIGN MOD_ASSIGN
%token LSHIFT_ASSIGN RSHIFT_ASSIGN AND_ASSIGN OR_ASSIGN XOR_ASSIGN
%token DO DEFER TYPEDEF DOTDOT DOTDOTEQ
%token EXTERN ELLIPSIS
%token AND OR NOT
%token GE LE EQ NE GT LT
%token ADDROF_FN FN ARROW TRY GLT
%token PLUS MINUS STAR SLASH MOD
%token CCPINCLUDE VOID
%token ARRAY MULTI ANY_KW PIPE
%token <str> IDENTIFIER STRING_LITERAL FLOAT_LITERAL INTERP_STRING
%token <num> NUMBER

%type <program> program
%type <node> static_var_decl
%type <class_node> class_decl struct_decl
%type <module_node> module_decl
%type <node_list> module_body
%type <node> module_member
%type <enum_node> enum_decl enum_body
%type <method_node> method_decl
%type <func_node> func_decl extern_decl
%type <field_node> field_decl
%type <type_node> type tuple_type type_item
%type <node> expr stmt return_stmt var_decl member_decl for_init ctor_decl
%type <node_list> type_list tparams ident_list class_body stmt_list param_list params arg_list args union_types include_list switch_arms field_init_list
%type <node> include_path
%type <node> if_stmt
%type <str> assign_op
%type <node_list> else_tail


/* Operator precedence, lowest to highest */
%right ASSIGN PLUS_ASSIGN MINUS_ASSIGN STAR_ASSIGN SLASH_ASSIGN MOD_ASSIGN LSHIFT_ASSIGN RSHIFT_ASSIGN AND_ASSIGN OR_ASSIGN XOR_ASSIGN
%right QUESTION COLON
%left OR
%left AND
%left PIPE
%left XOR
%left AMP
%left EQ NE
%left LT GT LE GE
%left LSHIFT RSHIFT
%left PLUS MINUS
%left STAR SLASH MOD
%right NOT TILDE UMINUS
%left AS
%left INC DEC
%left DOT
%left LBRACKET

%%

program:
    /* empty */ { root = make_program(); $$ = root; }
    | program include_stmt      { $$ = $1; }
    | program ccpinclude_stmt   { $$ = $1; }
    | program struct_decl {
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$2;
    }
    | program class_decl {
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$2;
    }
    | program func_decl {
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$2;
    }
    | program extern_decl {
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$2;
    }
    /* `extern link "raylib";` - `link` is not a keyword */
    | program EXTERN IDENTIFIER STRING_LITERAL SEMICOLON {
        $$ = $1;
        if (strcmp($3, "link") != 0) yyerror("expected `extern link \"name\";` or a function declaration");
        else {
            $$->links = realloc($$->links, ($$->link_count+1)*sizeof(char*));
            $$->links[$$->link_count++] = strndup($4 + 1, strlen($4) - 2);
        }
        free($3); free($4);
    }
    | program STATIC func_decl {
        $$ = $1;
        $3->is_public = 0;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$3;
    }
    | program enum_decl {
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$2;
    }
    | program static_var_decl {
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$2;
    }
    | program section_attr { $$ = $1; }
    | program TYPEDEF type IDENTIFIER SEMICOLON {
        add_type_alias($4, $3);
        free($4);
        $$ = $1;
    }
    /* plain top-level variable: `int counter = 0;` is `static int counter = 0;` */
    | program type IDENTIFIER ASSIGN expr SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $2; sv->var_name = $3; sv->initializer = $5;
        sv->is_const = 0; sv->array_size = 0;
        sv->section = pending_section; pending_section = NULL;
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)sv;
    }
    | program module_decl {
        $$ = $1;
        $$->declarations = realloc($$->declarations, ($$->decl_count+1)*sizeof(ASTNode*));
        $$->declarations[$$->decl_count++] = (ASTNode*)$2;
    }
    ;

include_stmt:
    INCLUDE LBRACE include_list RBRACE {
        NodeList* l = (NodeList*)$3;
        for (int i = 0; i < l->count; i++) {
            IdentifierNode* path = (IdentifierNode*)l->items[i];
            root->includes = realloc(root->includes, (root->include_count+1)*sizeof(char*));
            root->includes[root->include_count++] = path->name;
        }
        free(l->items); free(l);
    }
    | INCLUDE LBRACE include_list RBRACE SEMICOLON {
        NodeList* l = (NodeList*)$3;
        for (int i = 0; i < l->count; i++) {
            IdentifierNode* path = (IdentifierNode*)l->items[i];
            root->includes = realloc(root->includes, (root->include_count+1)*sizeof(char*));
            root->includes[root->include_count++] = path->name;
        }
        free(l->items); free(l);
    }
    ;

ccpinclude_stmt:
    CCPINCLUDE STRING_LITERAL SEMICOLON {
        /* strip surrounding quotes from the string literal */
        int len = strlen($2);
        char *stripped = malloc(len - 1);
        strncpy(stripped, $2 + 1, len - 2);
        stripped[len - 2] = '\0';
        root->cpp_includes = realloc(root->cpp_includes, (root->cpp_include_count+1)*sizeof(char*));
        root->cpp_includes[root->cpp_include_count++] = stripped;
        free($2);
    }
    | CCPINCLUDE STRING_LITERAL {
        int len = strlen($2);
        char *stripped = malloc(len - 1);
        strncpy(stripped, $2 + 1, len - 2);
        stripped[len - 2] = '\0';
        root->cpp_includes = realloc(root->cpp_includes, (root->cpp_include_count+1)*sizeof(char*));
        root->cpp_includes[root->cpp_include_count++] = stripped;
        free($2);
    }
    ;

include_list:
    include_path                                { NodeList* l=list_new(); list_add(l,$1); $$=l; }
    | include_list COMMA include_path           { NodeList* l=(NodeList*)$1; list_add(l,$3); $$=l; }
    | include_list COMMA                        { $$ = $1; }
    ;

include_path:
    IDENTIFIER {
        /* build path string incrementally using an IdentifierNode to carry it */
        $$ = (ASTNode*)make_identifier($1);
    }
    | include_path DOT IDENTIFIER {
        /* append .IDENTIFIER to the accumulated path string */
        IdentifierNode* prev = (IdentifierNode*)$1;
        int len = strlen(prev->name) + 1 + strlen($3) + 1;
        char* combined = malloc(len);
        snprintf(combined, len, "%s.%s", prev->name, $3);
        free(prev->name);
        prev->name = combined;
        $$ = (ASTNode*)prev;
    }
    ;

/* @section("name") immediately before a static declaration. Doesn't build a
   node of its own — it just stashes the section name in `pending_section`,
   which the very next static_var_decl reduction reads and clears (see the
   `sv->section = pending_section; pending_section = NULL;` line duplicated
   into each static_var_decl production below). */
section_attr:
    SECTION_ATTR LPAREN STRING_LITERAL RPAREN {
        char *raw = $3;
        size_t len = strlen(raw);
        free(pending_section);
        if (len >= 2 && raw[0] == '"' && raw[len - 1] == '"') {
            pending_section = malloc(len - 1);
            memcpy(pending_section, raw + 1, len - 2);
            pending_section[len - 2] = '\0';
        } else {
            pending_section = strdup(raw);
        }
    }
    ;

static_var_decl:
    STATIC type IDENTIFIER ASSIGN expr SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $2;
        sv->var_name = $3;
        sv->initializer = $5;
        sv->is_const = 0; sv->array_size = 0;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    | STATIC type IDENTIFIER SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $2;
        sv->var_name = $3;
        sv->initializer = NULL;
        sv->is_const = 0; sv->array_size = 0;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    | PUBLIC STATIC type IDENTIFIER ASSIGN expr SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $3;
        sv->var_name = $4;
        sv->initializer = $6;
        sv->is_const = 0; sv->array_size = 0;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    | PUBLIC STATIC type IDENTIFIER SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $3;
        sv->var_name = $4;
        sv->initializer = NULL;
        sv->is_const = 0; sv->array_size = 0;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    | CONST type IDENTIFIER ASSIGN expr SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $2; sv->var_name = $3; sv->initializer = $5;
        sv->is_const = 1; sv->array_size = 0;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    | PUBLIC CONST type IDENTIFIER ASSIGN expr SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $3; sv->var_name = $4; sv->initializer = $6;
        sv->is_const = 1; sv->array_size = 0;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    | STATIC type IDENTIFIER LBRACKET NUMBER RBRACKET SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $2; sv->var_name = $3;
        sv->initializer = NULL; sv->is_const = 0; sv->array_size = (int)$5;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    | PUBLIC STATIC type IDENTIFIER LBRACKET NUMBER RBRACKET SEMICOLON {
        StaticVarNode *sv = calloc(1, sizeof(StaticVarNode));
        sv->base.type = NODE_STATIC_VAR; ast_stamp(&sv->base);
        memset(&sv->base.resolved_type, 0, sizeof(Type));
        sv->var_type = $3; sv->var_name = $4;
        sv->initializer = NULL; sv->is_const = 0; sv->array_size = (int)$6;
        sv->section = pending_section; pending_section = NULL;
        $$ = (ASTNode*)sv;
    }
    ;



/* ── struct: a by-value aggregate with methods ──────────────────────────────
   C++-shaped, and deliberately NOT a class: a struct lives where it is
   declared (stack slot, or inline inside another aggregate), is copied rather
   than referenced, has public fields, and has no constructor. `class` remains
   the heap/arena type created with `new`. That split is what lets kernel-ABI
   layouts like Timespec and SockAddrIn be expressed directly.  */
struct_decl:
    STRUCT IDENTIFIER GLT tparams GT LBRACE class_body RBRACE {
        $$ = make_class($2, 0);
        absorb_type_body($$, $7, 0);
        set_type_params(&$$->type_params, &$$->type_param_count, $4);
        mono_note_use();
    }
    | PUBLIC STRUCT IDENTIFIER GLT tparams GT LBRACE class_body RBRACE {
        $$ = make_class($3, 1);
        absorb_type_body($$, $8, 0);
        set_type_params(&$$->type_params, &$$->type_param_count, $5);
        mono_note_use();
    }
    | STRUCT IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($2, 0);
        absorb_type_body($$, $4, 0);
    }
    | PUBLIC STRUCT IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($3, 1);
        absorb_type_body($$, $5, 0);
    }
    | STRUCT IDENTIFIER LBRACE RBRACE        { $$ = make_class($2, 0); }
    | PUBLIC STRUCT IDENTIFIER LBRACE RBRACE { $$ = make_class($3, 1); }
    /* packed: no tail padding — for layouts the kernel or a C library dictates */
    | PACKED STRUCT IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($3, 0);
        $$->is_packed = 1;
        absorb_type_body($$, $5, 0);
    }
    | PUBLIC PACKED STRUCT IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($4, 1);
        $$->is_packed = 1;
        absorb_type_body($$, $6, 0);
    }
    ;

class_decl:
    CLASS IDENTIFIER GLT tparams GT LBRACE class_body RBRACE {
        $$ = make_class($2, 0);
        absorb_type_body($$, $7, 1);
        set_type_params(&$$->type_params, &$$->type_param_count, $4);
        mono_note_use();
    }
    | PUBLIC CLASS IDENTIFIER GLT tparams GT LBRACE class_body RBRACE {
        $$ = make_class($3, 1);
        absorb_type_body($$, $8, 1);
        set_type_params(&$$->type_params, &$$->type_param_count, $5);
        mono_note_use();
    }
    | PUBLIC CLASS IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($3, 1);
        NodeList* body = (NodeList*)$5;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            } else if (m->type == NODE_METHOD) {
                MethodNode* mn = (MethodNode*)m;
                if (mn->return_type.name && strcmp(mn->return_type.name, "__ctor__") == 0) {
                    $$->ctor_params = mn->params; $$->ctor_param_count = mn->param_count;
                    $$->ctor_body = mn->body; $$->ctor_body_count = mn->body_count;
                    $$->has_ctor = 1;
                } else {
                    $$->methods = realloc($$->methods, ($$->method_count+1)*sizeof(MethodNode*));
                    $$->methods[$$->method_count++] = mn;
                }
            }
        }
        free(body->items); free(body);
    }
    | CLASS IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($2, 0);
        NodeList* body = (NodeList*)$4;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            } else if (m->type == NODE_METHOD) {
                MethodNode* mn = (MethodNode*)m;
                if (mn->return_type.name && strcmp(mn->return_type.name, "__ctor__") == 0) {
                    $$->ctor_params = mn->params; $$->ctor_param_count = mn->param_count;
                    $$->ctor_body = mn->body; $$->ctor_body_count = mn->body_count;
                    $$->has_ctor = 1;
                } else {
                    $$->methods = realloc($$->methods, ($$->method_count+1)*sizeof(MethodNode*));
                    $$->methods[$$->method_count++] = mn;
                }
            }
        }
        free(body->items); free(body);
    }
    | PUBLIC CLASS IDENTIFIER LBRACE RBRACE { $$ = make_class($3, 1); }
    | CLASS IDENTIFIER LBRACE RBRACE        { $$ = make_class($2, 0); }
    /* packed variants */
    | PUBLIC PACKED CLASS IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($4, 1);
        $$->is_packed = 1;
        NodeList* body = (NodeList*)$6;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            } else if (m->type == NODE_METHOD) {
                MethodNode* mn = (MethodNode*)m;
                if (mn->return_type.name && strcmp(mn->return_type.name, "__ctor__") == 0) {
                    $$->ctor_params = mn->params; $$->ctor_param_count = mn->param_count;
                    $$->ctor_body = mn->body; $$->ctor_body_count = mn->body_count;
                    $$->has_ctor = 1;
                } else {
                    $$->methods = realloc($$->methods, ($$->method_count+1)*sizeof(MethodNode*));
                    $$->methods[$$->method_count++] = mn;
                }
            }
        }
        free(body->items); free(body);
    }
    | PACKED CLASS IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($3, 0);
        $$->is_packed = 1;
        NodeList* body = (NodeList*)$5;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            } else if (m->type == NODE_METHOD) {
                MethodNode* mn = (MethodNode*)m;
                if (mn->return_type.name && strcmp(mn->return_type.name, "__ctor__") == 0) {
                    $$->ctor_params = mn->params; $$->ctor_param_count = mn->param_count;
                    $$->ctor_body = mn->body; $$->ctor_body_count = mn->body_count;
                    $$->has_ctor = 1;
                } else {
                    $$->methods = realloc($$->methods, ($$->method_count+1)*sizeof(MethodNode*));
                    $$->methods[$$->method_count++] = mn;
                }
            }
        }
        free(body->items); free(body);
    }
    | PUBLIC PACKED CLASS IDENTIFIER LBRACE RBRACE { $$ = make_class($4, 1); $$->is_packed = 1; }
    | PACKED CLASS IDENTIFIER LBRACE RBRACE        { $$ = make_class($3, 0); $$->is_packed = 1; }
    /* union variants: all fields share offset 0, size = max field size */
    | UNION_KW CLASS IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($3, 0);
        $$->is_union = 1;
        NodeList* body = (NodeList*)$5;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            }
        }
        free(body->items); free(body);
    }
    | PUBLIC UNION_KW CLASS IDENTIFIER LBRACE class_body RBRACE {
        $$ = make_class($4, 1);
        $$->is_union = 1;
        NodeList* body = (NodeList*)$6;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            }
        }
        free(body->items); free(body);
    }
    | UNION_KW CLASS IDENTIFIER LBRACE RBRACE        { $$ = make_class($3, 0); $$->is_union = 1; }
    | PUBLIC UNION_KW CLASS IDENTIFIER LBRACE RBRACE { $$ = make_class($4, 1); $$->is_union = 1; }
    /* Constructor variant: class Foo { Foo(params) { ... } fields/methods } */
    | PUBLIC CLASS IDENTIFIER LBRACE IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE class_body RBRACE {
        $$ = make_class($3, 1);
        if ($7) {
            NodeList* pl = (NodeList*)$7;
            $$->ctor_params = pl->items; $$->ctor_param_count = pl->count; free(pl);
        }
        NodeList* cb = (NodeList*)$10;
        $$->ctor_body = cb->items; $$->ctor_body_count = cb->count; free(cb);
        $$->has_ctor = 1;
        NodeList* body = (NodeList*)$12;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            } else if (m->type == NODE_METHOD) {
                $$->methods = realloc($$->methods, ($$->method_count+1)*sizeof(MethodNode*));
                $$->methods[$$->method_count++] = (MethodNode*)m;
            }
        }
        free(body->items); free(body);
    }
    | CLASS IDENTIFIER LBRACE IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE class_body RBRACE {
        $$ = make_class($2, 0);
        if ($6) {
            NodeList* pl = (NodeList*)$6;
            $$->ctor_params = pl->items; $$->ctor_param_count = pl->count; free(pl);
        }
        NodeList* cb = (NodeList*)$9;
        $$->ctor_body = cb->items; $$->ctor_body_count = cb->count; free(cb);
        $$->has_ctor = 1;
        NodeList* body = (NodeList*)$11;
        for (int i = 0; i < body->count; i++) {
            ASTNode* m = body->items[i];
            if (m->type == NODE_FIELD) {
                $$->fields = realloc($$->fields, ($$->field_count+1)*sizeof(FieldNode*));
                $$->fields[$$->field_count++] = (FieldNode*)m;
            } else if (m->type == NODE_METHOD) {
                $$->methods = realloc($$->methods, ($$->method_count+1)*sizeof(MethodNode*));
                $$->methods[$$->method_count++] = (MethodNode*)m;
            }
        }
        free(body->items); free(body);
    }
    ;

enum_decl:
    ENUM IDENTIFIER LBRACE enum_body RBRACE {
        free($4->name);
        $4->name = strdup($2); $4->is_public = 0;
        free($2); $$ = $4;
    }
    | PUBLIC ENUM IDENTIFIER LBRACE enum_body RBRACE {
        free($5->name);
        $5->name = strdup($3); $5->is_public = 1;
        free($3); $$ = $5;
    }
    ;

enum_body:
    IDENTIFIER {
        EnumNode *en = make_enum("__enum_tmp__", 0);
        en->variants = realloc(en->variants, sizeof(EnumVariant));
        en->variants[0].name  = strdup($1);
        en->variants[0].value = 0;
        en->variant_count = 1;
        free($1); $$ = en;
    }
    | enum_body COMMA IDENTIFIER {
        EnumNode *en = $1;
        /* one more than the previous variant, so `A, B = 5, C` gives C == 6 */
        int next_val = en->variants[en->variant_count - 1].value + 1;
        en->variants = realloc(en->variants,
                               (en->variant_count + 1) * sizeof(EnumVariant));
        en->variants[en->variant_count].name  = strdup($3);
        en->variants[en->variant_count].value = next_val;
        en->variant_count++;
        free($3); $$ = en;
    }
    | enum_body COMMA { $$ = $1; }
    | IDENTIFIER ASSIGN NUMBER {
        EnumNode *en = make_enum("__enum_tmp__", 0);
        en->variants = realloc(en->variants, sizeof(EnumVariant));
        en->variants[0].name  = strdup($1);
        en->variants[0].value = (int)$3;
        en->variant_count = 1;
        free($1); $$ = en;
    }
    | enum_body COMMA IDENTIFIER ASSIGN NUMBER {
        EnumNode *en = $1;
        en->variants = realloc(en->variants, (en->variant_count + 1) * sizeof(EnumVariant));
        en->variants[en->variant_count].name  = strdup($3);
        en->variants[en->variant_count].value = (int)$5;
        en->variant_count++;
        free($3); $$ = en;
    }
    ;

module_decl:
    MODULE IDENTIFIER LBRACE module_body RBRACE {
        $$ = make_module($2);
        free($2);
        NodeList *body = (NodeList*)$4;
        for (int i = 0; i < body->count; i++) {
            ASTNode *m = body->items[i];
            if (!m) continue;
            if (m->type == NODE_FUNC) {
                FuncNode *fn = (FuncNode *)m;
                $$->funcs = realloc($$->funcs, ($$->func_count + 1) * sizeof(FuncNode *));
                $$->func_is_public = realloc($$->func_is_public, ($$->func_count + 1) * sizeof(int));
                $$->func_is_public[$$->func_count] = fn->is_public;
                fn->module_name = strdup($$->name);
                $$->funcs[$$->func_count++] = fn;
            } else if (m->type == NODE_STATIC_VAR) {
                StaticVarNode *sv = (StaticVarNode *)m;
                $$->statics = realloc($$->statics, ($$->static_count + 1) * sizeof(StaticVarNode *));
                $$->statics[$$->static_count++] = sv;
            }
        }
        free(body->items); free(body);
    }
    ;

module_body:
    /* empty */ { $$ = list_new(); }
    | module_body module_member {
        NodeList *l = (NodeList*)$1;
        if ($2) list_add(l, $2);
        $$ = l;
    }
    ;

module_member:
    PUBLIC func_decl {
        $2->is_public = 1;
        $$ = (ASTNode*)$2;
    }
    | func_decl {
        $1->is_public = 0;
        $$ = (ASTNode*)$1;
    }
    | STATIC func_decl {
        $2->is_public = 0;
        $$ = (ASTNode*)$2;
    }
    | static_var_decl { $$ = $1; }
    ;

/* a function defined in C */
extern_decl:
    EXTERN type IDENTIFIER LPAREN param_list RPAREN SEMICOLON {
        $$ = make_func($2, $3); $$->is_extern = 1;
        if ($5) { NodeList* pl=(NodeList*)$5; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
    }
    | EXTERN type QUESTION IDENTIFIER LPAREN param_list RPAREN SEMICOLON {
        Type t=$2; t.nullable=1;
        $$ = make_func(t, $4); $$->is_extern = 1;
        if ($6) { NodeList* pl=(NodeList*)$6; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
    }
    | EXTERN type IDENTIFIER LPAREN params COMMA ELLIPSIS RPAREN SEMICOLON {
        $$ = make_func($2, $3); $$->is_extern = 1; $$->is_variadic = 1;
        NodeList* pl=(NodeList*)$5; $$->params=pl->items; $$->param_count=pl->count; free(pl);
    }
    ;

func_decl:
    type IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = make_func($1, $2);
        if ($4) { NodeList* pl=(NodeList*)$4; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
        NodeList* sl=(NodeList*)$7; $$->body=sl->items; $$->body_count=sl->count; free(sl);
    }
    | type QUESTION IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        Type t=$1; t.nullable=1;
        $$ = make_func(t, $3);
        if ($5) { NodeList* pl=(NodeList*)$5; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
        NodeList* sl=(NodeList*)$8; $$->body=sl->items; $$->body_count=sl->count; free(sl);
    }
    /* generic function: T max<T>(T a, T b) { ... } */
    | type IDENTIFIER GLT tparams GT LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = build_func($1, $2, $7, $10);
        set_type_params(&$$->type_params, &$$->type_param_count, $4);
        mono_note_use();
    }
    /* tuple result: (int, Error?) parse(str s) { ... } */
    | tuple_type IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = build_func($1, $2, $4, $7);
    }
    | tuple_type IDENTIFIER GLT tparams GT LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = build_func($1, $2, $7, $10);
        set_type_params(&$$->type_params, &$$->type_param_count, $4);
    }
    /* naked variants */
    | NAKED type IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = make_func($2, $3);
        $$->is_naked = 1;
        if ($5) { NodeList* pl=(NodeList*)$5; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
        NodeList* sl=(NodeList*)$8; $$->body=sl->items; $$->body_count=sl->count; free(sl);
    }
    /* error recovery: a bad function signature — skip to the closing brace */
    | error LBRACE stmt_list RBRACE {
        $$ = make_func(make_simple_type("void", 0), "<error>");
        yyerrok;
    }
    ;

class_body:
    member_decl { NodeList* l=list_new(); if ($1) list_add(l,$1); $$=l; }
    | class_body member_decl { NodeList* l=(NodeList*)$1; if ($2) list_add(l,$2); $$=l; }
    ;

member_decl:
    field_decl  { $$ = (ASTNode*)$1; }
    | method_decl { $$ = (ASTNode*)$1; }
    | PUBLIC method_decl { $$ = (ASTNode*)$2; }  /* methods are always public */
    | ctor_decl { $$ = (ASTNode*)$1; }
    /* error recovery: skip a malformed member up to the next '}' or ';' */
    | error SEMICOLON { $$ = NULL; yyerrok; }
    ;

ctor_decl:
    IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        Type void_t; memset(&void_t, 0, sizeof(void_t)); void_t.kind = TYPE_SIMPLE; void_t.name = strdup("__ctor__");
        MethodNode* mn = make_method(void_t, $1);
        if ($3) { NodeList* pl=(NodeList*)$3; mn->params=pl->items; mn->param_count=pl->count; free(pl); }
        NodeList* sl=(NodeList*)$6; mn->body=sl->items; mn->body_count=sl->count; free(sl);
        $$ = (ASTNode*)mn;
    }
    ;

field_decl:
    PRIVATE type IDENTIFIER SEMICOLON { $$ = make_field($2, $3, 0); ((FieldNode *)$$)->is_private = 1; }
    | PUBLIC type IDENTIFIER SEMICOLON  { $$ = make_field($2, $3, 1); }
    | type IDENTIFIER SEMICOLON         { $$ = make_field($1, $2, 0); }
    | tuple_type IDENTIFIER SEMICOLON   { $$ = make_field($1, $2, 0); }
    /* Fixed-size array field, e.g. `uint64 id[4];` — ast_field_byte_width()/
       ast_field_offset() in ast.c already understand TYPE_ARRAY fields with
       fixed_size > 0 (addressed as a whole block, sized as width*count) -
       this was only ever missing the grammar to actually declare one. Needed
       for hardware descriptor tables (GDT/IDT) and boot-protocol request
       structs (Limine's `id[4]` magic-number array) alike. */
    | type IDENTIFIER LBRACKET NUMBER RBRACKET SEMICOLON {
        $$ = make_field(make_array_type($1, (int)$4), $2, 0);
    }
    | PUBLIC type IDENTIFIER LBRACKET NUMBER RBRACKET SEMICOLON {
        $$ = make_field(make_array_type($2, (int)$5), $3, 1);
    }
    | PRIVATE type IDENTIFIER LBRACKET NUMBER RBRACKET SEMICOLON {
        $$ = make_field(make_array_type($2, (int)$5), $3, 0);
    }
    ;

method_decl:
    type IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = make_method($1, $2);
        if ($4) { NodeList* pl=(NodeList*)$4; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
        NodeList* sl=(NodeList*)$7; $$->body=sl->items; $$->body_count=sl->count; free(sl);
    }
    /* generic method: T map<U>(fn(T) -> U f) { ... } */
    | type IDENTIFIER GLT tparams GT LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = build_method($1, $2, $7, $10);
        set_type_params(&$$->type_params, &$$->type_param_count, $4);
        mono_note_use();
    }
    | type QUESTION IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        Type t=$1; t.nullable=1;
        $$ = make_method(t, $3);
        if ($5) { NodeList* pl=(NodeList*)$5; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
        NodeList* sl=(NodeList*)$8; $$->body=sl->items; $$->body_count=sl->count; free(sl);
    }
    | tuple_type IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = build_method($1, $2, $4, $7);
    }
    | NAKED type IDENTIFIER LPAREN param_list RPAREN LBRACE stmt_list RBRACE {
        $$ = make_method($2, $3);
        $$->is_naked = 1;
        if ($5) { NodeList* pl=(NodeList*)$5; $$->params=pl->items; $$->param_count=pl->count; free(pl); }
        NodeList* sl=(NodeList*)$8; $$->body=sl->items; $$->body_count=sl->count; free(sl);
    }
    ;

param_list:
    /* empty */ { $$ = NULL; }
    | params    { $$ = $1; }
    ;

params:
    type IDENTIFIER {
        NodeList* l=list_new();
        list_add(l,(ASTNode*)make_var_decl($1,$2,NULL));
        $$=l;
    }
    | type IDENTIFIER ASSIGN expr {
        /* default value; the initializer slot is otherwise unused on params */
        NodeList* l=list_new();
        list_add(l,(ASTNode*)make_var_decl($1,$2,$4));
        $$=l;
    }
    | tuple_type IDENTIFIER {
        NodeList* l=list_new();
        list_add(l,(ASTNode*)make_var_decl($1,$2,NULL));
        $$=l;
    }
    | params COMMA type IDENTIFIER {
        NodeList* l=(NodeList*)$1;
        list_add(l,(ASTNode*)make_var_decl($3,$4,NULL));
        $$=l;
    }
    | params COMMA tuple_type IDENTIFIER {
        NodeList* l=(NodeList*)$1;
        list_add(l,(ASTNode*)make_var_decl($3,$4,NULL));
        $$=l;
    }
    | params COMMA type IDENTIFIER ASSIGN expr {
        NodeList* l=(NodeList*)$1;
        list_add(l,(ASTNode*)make_var_decl($3,$4,$6));
        $$=l;
    }
    ;

arg_list:
    /* empty */ { $$ = list_new(); }
    | args      { $$ = $1; }
    ;

args:
    expr { NodeList* l=list_new(); list_add(l,$1); $$=l; }
    | args COMMA expr { NodeList* l=(NodeList*)$1; list_add(l,$3); $$=l; }
    ;

/* type_list: comma-separated types, for fn(A, B) -> R (a TypeList*, like union_types) */
type_item:
    type { $$ = $1; }
    | type QUESTION { $$ = $1; $$.nullable = 1; }
    ;

type_list:
    type_item {
        TypeList* tl = typelist_new();
        typelist_add(tl, $1);
        $$ = (void*)tl;
    }
    | type_list COMMA type_item {
        TypeList* tl = (TypeList*)$1;
        typelist_add(tl, $3);
        $$ = (void*)tl;
    }
    ;

tparams:
    IDENTIFIER {
        NodeList* l = list_new();
        list_add(l, (ASTNode*)make_identifier($1));
        $$ = l;
    }
    | tparams COMMA IDENTIFIER {
        NodeList* l = (NodeList*)$1;
        list_add(l, (ASTNode*)make_identifier($3));
        $$ = l;
    }
    /* bounded: T: Ord */
    | IDENTIFIER COLON IDENTIFIER {
        NodeList* l = list_new();
        IdentifierNode* id = make_identifier($1); id->bound = $3;
        list_add(l, (ASTNode*)id);
        $$ = l;
    }
    | tparams COMMA IDENTIFIER COLON IDENTIFIER {
        NodeList* l = (NodeList*)$1;
        IdentifierNode* id = make_identifier($3); id->bound = $5;
        list_add(l, (ASTNode*)id);
        $$ = l;
    }
    ;

ident_list:
    IDENTIFIER {
        NodeList* l = list_new();
        list_add(l, (ASTNode*)make_identifier($1));
        $$ = l;
    }
    | ident_list COMMA IDENTIFIER {
        NodeList* l = (NodeList*)$1;
        list_add(l, (ASTNode*)make_identifier($3));
        $$ = l;
    }
    ;

/* (A, B) - a tuple type, usable as a function's return type */
tuple_type:
    LPAREN type_list RPAREN { $$ = tuple_type_of($2); }
    ;

/* union_types: pipe-separated list of types for multi<A | B | ...>
   We reuse void* node_list slot but store a TypeList* instead */
union_types:
    type {
        TypeList* tl = typelist_new();
        typelist_add(tl, $1);
        $$ = (void*)tl;
    }
    | union_types PIPE type {
        TypeList* tl = (TypeList*)$1;
        typelist_add(tl, $3);
        $$ = (void*)tl;
    }
    ;

type:
    INT        { $$ = make_simple_type("int",   0); }
    | STRING   { $$ = make_simple_type("str",   0); }
    | ERROR    { $$ = make_simple_type("Error", 0); }
    | VOID     { $$ = make_simple_type("void",  0); }
    | BOOL     { $$ = make_simple_type("bool",  0); }
    | USIZE    { $$ = make_simple_type("usize", 0); }
    | ISIZE    { $$ = make_simple_type("isize", 0); }
| STAR type  { $$ = make_rawptr_type($2); }
| AMP  type  { $$ = make_ref_type($2); }
    | IDENTIFIER { $$ = resolve_type_name($1); }
    /* generic instantiation: Box<int>, Pair<str, int> */
    | IDENTIFIER GLT type_list GT { $$ = generic_type($1, $3); }
    /* typed function pointer: fn(int, int) -> int */
    | FN LPAREN RPAREN ARROW type { $$ = make_fn_type(NULL, 0, $5); }
    | FN LPAREN type_list RPAREN ARROW type {
        TypeList* tl = (TypeList*)$3;
        $$ = make_fn_type(tl->items, tl->count, $6);
        free(tl->items); free(tl);
    }
    /* array<T> */
    | ARRAY LT type GT                      { $$ = make_array_type($3, 0); }
    /* array<array<T>>: the lexer reads the closing '>>' as one shift token */
    | ARRAY LT ARRAY LT type RSHIFT         { $$ = make_array_type(make_array_type($5, 0), 0); }
    /* array<T, N> */
    | ARRAY LT type COMMA NUMBER GT         { $$ = make_array_type($3, $5); }
    /* multi<any> */
    | MULTI LT ANY_KW GT                    { $$ = make_multi_type(NULL, 0, 1, 0); }
    /* multi<any, N> */
    | MULTI LT ANY_KW COMMA NUMBER GT       { $$ = make_multi_type(NULL, 0, 1, $5); }
    /* multi<A | B | ...> */
    | MULTI LT union_types GT {
        TypeList* tl = (TypeList*)$3;
        $$ = make_multi_type(tl->items, tl->count, 0, 0);
        free(tl->items); free(tl);
    }
    /* multi<A | B | ..., N> */
    | MULTI LT union_types COMMA NUMBER GT {
        TypeList* tl = (TypeList*)$3;
        $$ = make_multi_type(tl->items, tl->count, 0, $5);
        free(tl->items); free(tl);
    }
    ;

stmt_list:
    /* empty */ { $$ = list_new(); }
    | stmt_list stmt {
        NodeList* l=(NodeList*)$1;
        if ($2 && $2->type == NODE_SPLICE) {
            SpliceNode* sp = (SpliceNode*)$2;
            for (int i = 0; i < sp->count; i++) list_add(l, sp->items[i]);
            free(sp->items); free(sp);
        } else if ($2) list_add(l,$2);
        $$=l;
    }
    ;

if_stmt:
    IF LPAREN expr RPAREN LBRACE stmt_list RBRACE else_tail {
        IfNode* ifn = make_if($3);
        NodeList* ts = (NodeList*)$6;
        ifn->then_body = ts->items; ifn->then_count = ts->count; free(ts);
        if ($8) {
            NodeList* et = (NodeList*)$8;
            ifn->else_body = et->items; ifn->else_count = et->count; free(et);
        }
        $$ = (ASTNode*)ifn;
    }
    ;

else_tail:
    /* empty */ { $$ = NULL; }
    | ELSE LBRACE stmt_list RBRACE { $$ = $3; }
    | ELSE if_stmt {
        NodeList* l = list_new();
        list_add(l, $2);
        $$ = (void*)l;
    }
    ;

stmt:
    var_decl
    | return_stmt
    /* function-local static: `static int x = 0;` or `static int buf[N];` */
    | static_var_decl { $$ = $1; }
    /* error recovery: skip a malformed statement up to the next ';' */
    | error SEMICOLON { $$ = NULL; yyerrok; }
    /* defer call();   /   defer { ...statements... }   - runs when the function returns */
    | DEFER expr SEMICOLON {
        ASTNode **b = malloc(sizeof(ASTNode*));
        b[0] = $2;
        $$ = (ASTNode*)make_defer(b, 1);
    }
    | DEFER LBRACE stmt_list RBRACE {
        NodeList *sl = (NodeList*)$3;
        $$ = (ASTNode*)make_defer(sl->items, sl->count);
        free(sl);
    }
    | BREAK SEMICOLON    { $$ = (ASTNode*)make_break(); }
    | CONTINUE SEMICOLON { $$ = (ASTNode*)make_continue(); }
    | ASM_BLOCK {
        AsmBlockNode *ab = calloc(1, sizeof(AsmBlockNode));
        ab->base.type = NODE_ASM_BLOCK; ast_stamp(&ab->base);
        ab->base.resolved_type.kind = TYPE_SIMPLE;
        ab->base.resolved_type.nullable = 0;
        ab->base.resolved_type.name = NULL;
        ab->base.resolved_type.elem_types = NULL;
        ab->base.resolved_type.elem_type_count = 0;
        ab->base.resolved_type.is_any = 0;
        ab->base.resolved_type.fixed_size = 0;
        ab->base.resolved_type.is_fn = 0; ab->base.resolved_type.fn_ret = NULL;
        ab->base.resolved_type.type_args = NULL; ab->base.resolved_type.type_arg_count = 0;
        ab->body = $1;
        $$ = (ASTNode*)ab;
    }
| UNSAFE LBRACE stmt_list RBRACE {
    NodeList *sl = (NodeList*)$3;
    $$ = (ASTNode*)make_unsafe_block(sl->items, sl->count);
    free(sl);
}
    | expr SEMICOLON { $$ = $1; }
    /* volatile write: volatile *lhs = rhs; */
    | VOLATILE STAR expr ASSIGN expr SEMICOLON {
        UnaryOpNode *deref = (UnaryOpNode*)make_unary_op("deref", $3, 0);
        deref->is_volatile = 1;
        /* Represent as a NODE_ASSIGN-like structure using member_assign trick.
           We store it as a special unary deref on the lhs wrapped in an assign.
           Use a BinaryOpNode with op "volatile_store", lhs=ptr, rhs=value. */
        BinaryOpNode *vs = (BinaryOpNode*)make_binary_op("volatile_store", $3, $5);
        $$ = (ASTNode*)vs;
    }
    /* plain deref-write: *ptr = val; */
    | STAR expr ASSIGN expr SEMICOLON {
        BinaryOpNode *ds = (BinaryOpNode*)make_binary_op("deref_store", $2, $4);
        $$ = (ASTNode*)ds;
    }
    /* := declare-assign (type inferred as auto) */
    | IDENTIFIER DECLARE_ASSIGN expr SEMICOLON {
        $$ = (ASTNode*)make_var_decl(make_simple_type("auto", 0), $1, $3);
    }
    /* destructuring: `v, err := f();` declares one variable per tuple element
       (a `_` skips one). Rewritten to a hidden tuple variable plus a := per name. */
    | IDENTIFIER COMMA ident_list DECLARE_ASSIGN expr SEMICOLON {
        char tmp[48]; snprintf(tmp, sizeof tmp, "__tup%d", destructure_counter++);
        NodeList* names = (NodeList*)$3;
        int total = names->count + 1;
        ASTNode **items = malloc((total + 1) * sizeof(ASTNode*));
        int n = 0;
        items[n++] = (ASTNode*)make_var_decl(make_simple_type("auto", 0), strdup(tmp), $5);
        for (int i = 0; i < total; i++) {
            char *nm = i == 0 ? $1 : ((IdentifierNode*)names->items[i-1])->name;
            if (strcmp(nm, "_") == 0) continue;
            char field[16]; snprintf(field, sizeof field, "_%d", i);
            ASTNode *acc = (ASTNode*)make_member_access((ASTNode*)make_identifier(strdup(tmp)), strdup(field));
            items[n++] = (ASTNode*)make_var_decl(make_simple_type("auto", 0), nm, acc);
        }
        free(names->items); free(names);
        $$ = (ASTNode*)make_splice(items, n);
    }
    /* simple assign */
    | IDENTIFIER ASSIGN expr SEMICOLON {
        $$ = (ASTNode*)make_assign($1, $3);
    }
    /* compound assign: x += e; x <<= e; ... */
    | IDENTIFIER assign_op expr SEMICOLON { $$ = (ASTNode*)make_compound_assign($2, $1, $3); }
    /* compound assign through a field / element / pointer:
       p.x += e;   a[i] -= e;   *p |= e;
       Rewritten to a plain store of `target op e`, so the target expression is
       evaluated twice - keep side effects out of it. */
    | expr DOT IDENTIFIER assign_op expr SEMICOLON {
        char op[4]; strncpy(op, $4, strlen($4) - 1); op[strlen($4) - 1] = '\0';
        $$ = (ASTNode*)make_member_assign($1, $3,
                 (ASTNode*)make_binary_op(op, (ASTNode*)make_member_access($1, strdup($3)), $5));
    }
    | expr LBRACKET expr RBRACKET assign_op expr SEMICOLON {
        char op[4]; strncpy(op, $5, strlen($5) - 1); op[strlen($5) - 1] = '\0';
        $$ = (ASTNode*)make_index_assign($1, $3,
                 (ASTNode*)make_binary_op(op, (ASTNode*)make_index($1, $3), $6));
    }
    | STAR expr assign_op expr SEMICOLON {
        char op[4]; strncpy(op, $3, strlen($3) - 1); op[strlen($3) - 1] = '\0';
        $$ = (ASTNode*)make_binary_op("deref_store", $2,
                 (ASTNode*)make_binary_op(op, (ASTNode*)make_unary_op("deref", $2, 0), $4));
    }
    /* member assign: obj.field = expr */
    | expr DOT IDENTIFIER ASSIGN expr SEMICOLON {
        $$ = (ASTNode*)make_member_assign($1, $3, $5);
    }
    /* index assign: expr[expr] = expr */
    | expr LBRACKET expr RBRACKET ASSIGN expr SEMICOLON {
        $$ = (ASTNode*)make_index_assign($1, $3, $6);
    }
    /* if / else if / else */
    | if_stmt { $$ = $1; }
    /* while */
    | WHILE LPAREN expr RPAREN LBRACE stmt_list RBRACE {
        WhileNode* wn = make_while($3);
        NodeList* sl=(NodeList*)$6; wn->body=sl->items; wn->body_count=sl->count; free(sl);
        $$ = (ASTNode*)wn;
    }
    /* for */
    | FOR LPAREN for_init SEMICOLON expr SEMICOLON for_init RPAREN LBRACE stmt_list RBRACE {
        ForNode* fn = make_for($3, $5, $7);
        NodeList* sl=(NodeList*)$10; fn->body=sl->items; fn->body_count=sl->count; free(sl);
        $$ = (ASTNode*)fn;
    }
    | FOR LPAREN for_init SEMICOLON expr SEMICOLON RPAREN LBRACE stmt_list RBRACE {
        ForNode* fn = make_for($3, $5, NULL);
        NodeList* sl=(NodeList*)$9; fn->body=sl->items; fn->body_count=sl->count; free(sl);
        $$ = (ASTNode*)fn;
    }
    /* do { body } while (cond);  - see do_while_counter */
    | DO LBRACE stmt_list RBRACE WHILE LPAREN expr RPAREN SEMICOLON {
        char flag[48]; snprintf(flag, sizeof(flag), "__do_first_%d", do_while_counter++);
        /* flag declared in an enclosing scope alongside the loop: emit as an
           `if (true) { bool flag = true; while (...) {...} }` wrapper so the
           declaration and loop travel as one statement */
        NodeList* sl=(NodeList*)$3;
        NodeList* inner = list_new();
        list_add(inner, (ASTNode*)make_assign(flag, (ASTNode*)make_literal("false", LIT_BOOL)));
        for (int i = 0; i < sl->count; i++) list_add(inner, sl->items[i]);
        WhileNode* wn = make_while((ASTNode*)make_binary_op("||", (ASTNode*)make_identifier(strdup(flag)), $7));
        wn->body = inner->items; wn->body_count = inner->count; free(inner);
        free(sl->items); free(sl);
        IfNode* wrap = make_if((ASTNode*)make_literal("true", LIT_BOOL));
        wrap->then_body = malloc(2 * sizeof(ASTNode*));
        wrap->then_body[0] = (ASTNode*)make_var_decl(make_simple_type("bool", 0), strdup(flag),
                                                     (ASTNode*)make_literal("true", LIT_BOOL));
        wrap->then_body[1] = (ASTNode*)wn;
        wrap->then_count = 2;
        $$ = (ASTNode*)wrap;
    }
    /* range loops: for (i in a..b) is i = a .. b-1;  for (i in a..=b) includes b */
    | FOR LPAREN IDENTIFIER IN expr DOTDOT expr RPAREN LBRACE stmt_list RBRACE {
        ForNode* fn = make_for(
            (ASTNode*)make_var_decl(make_simple_type("int", 0), strdup($3), $5),
            (ASTNode*)make_binary_op("<", (ASTNode*)make_identifier(strdup($3)), $7),
            (ASTNode*)make_compound_assign("+=", $3, (ASTNode*)make_literal("1", LIT_INT)));
        NodeList* sl=(NodeList*)$10; fn->body=sl->items; fn->body_count=sl->count; free(sl);
        $$ = (ASTNode*)fn;
    }
    | FOR LPAREN IDENTIFIER IN expr DOTDOTEQ expr RPAREN LBRACE stmt_list RBRACE {
        ForNode* fn = make_for(
            (ASTNode*)make_var_decl(make_simple_type("int", 0), strdup($3), $5),
            (ASTNode*)make_binary_op("<=", (ASTNode*)make_identifier(strdup($3)), $7),
            (ASTNode*)make_compound_assign("+=", $3, (ASTNode*)make_literal("1", LIT_INT)));
        NodeList* sl=(NodeList*)$10; fn->body=sl->items; fn->body_count=sl->count; free(sl);
        $$ = (ASTNode*)fn;
    }
    /* for-in: for (item in collection) */
    | FOR LPAREN IDENTIFIER IN expr RPAREN LBRACE stmt_list RBRACE {
        ForInNode* fn = make_for_in($3, 0, $5);
        NodeList* sl=(NodeList*)$8; fn->body=sl->items; fn->body_count=sl->count; free(sl);
        free($3);
        $$ = (ASTNode*)fn;
    }
    /* for-in by reference: for (&item in collection) */
    | FOR LPAREN AMP IDENTIFIER IN expr RPAREN LBRACE stmt_list RBRACE {
        ForInNode* fn = make_for_in($4, 1, $6);
        NodeList* sl=(NodeList*)$9; fn->body=sl->items; fn->body_count=sl->count; free(sl);
        free($4);
        $$ = (ASTNode*)fn;
    }
    /* switch */
    | SWITCH LPAREN expr RPAREN LBRACE switch_arms RBRACE {
        SwitchNode* sn = make_switch($3);
        NodeList* arms = (NodeList*)$6;
        sn->cases = (SwitchCaseNode**)arms->items;
        sn->case_count = arms->count;
        free(arms);
        $$ = (ASTNode*)sn;
    }
    ;

assign_op:
    PLUS_ASSIGN    { $$ = "+="; }
    | MINUS_ASSIGN { $$ = "-="; }
    | STAR_ASSIGN  { $$ = "*="; }
    | SLASH_ASSIGN { $$ = "/="; }
    | MOD_ASSIGN   { $$ = "%="; }
    | LSHIFT_ASSIGN { $$ = "<<="; }
    | RSHIFT_ASSIGN { $$ = ">>="; }
    | AND_ASSIGN   { $$ = "&="; }
    | OR_ASSIGN    { $$ = "|="; }
    | XOR_ASSIGN   { $$ = "^="; }
    ;

switch_arms:
    /* empty */ { $$ = list_new(); }
    | switch_arms CASE expr COLON LBRACE stmt_list RBRACE {
        NodeList* l = (NodeList*)$1;
        SwitchCaseNode* c = make_switch_case($3, 0);
        NodeList* body = (NodeList*)$6; c->body = body->items; c->body_count = body->count; free(body);
        list_add(l, (ASTNode*)c); $$ = l;
    }
    | switch_arms DEFAULT COLON LBRACE stmt_list RBRACE {
        NodeList* l = (NodeList*)$1;
        SwitchCaseNode* c = make_switch_case(NULL, 1);
        NodeList* body = (NodeList*)$5; c->body = body->items; c->body_count = body->count; free(body);
        list_add(l, (ASTNode*)c); $$ = l;
    }
    ;

for_init:
    type IDENTIFIER ASSIGN expr { $$ = (ASTNode*)make_var_decl($1, $2, $4); }
    | type IDENTIFIER           { $$ = (ASTNode*)make_var_decl($1, $2, NULL); }
    | IDENTIFIER ASSIGN expr    { $$ = (ASTNode*)make_assign($1, $3); }
    | IDENTIFIER INC            { $$ = (ASTNode*)make_unary_op("++", (ASTNode*)make_identifier($1), 1); }
    | IDENTIFIER DEC            { $$ = (ASTNode*)make_unary_op("--", (ASTNode*)make_identifier($1), 1); }
    | INC IDENTIFIER            { $$ = (ASTNode*)make_unary_op("++", (ASTNode*)make_identifier($2), 0); }
    | DEC IDENTIFIER            { $$ = (ASTNode*)make_unary_op("--", (ASTNode*)make_identifier($2), 0); }
    | IDENTIFIER assign_op expr { $$ = (ASTNode*)make_compound_assign($2, $1, $3); }
    | /* empty */               { $$ = NULL; }
    ;

var_decl:
    tuple_type IDENTIFIER ASSIGN expr SEMICOLON { $$ = (ASTNode*)make_var_decl($1, $2, $4); }
    | tuple_type IDENTIFIER SEMICOLON           { $$ = (ASTNode*)make_var_decl($1, $2, NULL); }
    | type IDENTIFIER ASSIGN expr SEMICOLON { $$ = (ASTNode*)make_var_decl($1, $2, $4); }
    | type IDENTIFIER SEMICOLON           { $$ = (ASTNode*)make_var_decl($1, $2, NULL); }
    /* struct literal with the type name inferred from the declared type:
       `Color bleh = { r: 1, ... };` instead of `Color bleh = Color { ... };` */
    | type IDENTIFIER ASSIGN LBRACE field_init_list RBRACE SEMICOLON {
        StructLiteralNode *sl = calloc(1, sizeof(StructLiteralNode));
        sl->base.type = NODE_STRUCT_LITERAL; ast_stamp(&sl->base);
        memset(&sl->base.resolved_type, 0, sizeof(Type));
        sl->class_name = type_class_name(&$1);
        NodeList *fl = (NodeList*)$5;
        sl->field_count  = fl->count / 2;
        sl->field_names  = malloc(sl->field_count * sizeof(char*));
        sl->field_values = malloc(sl->field_count * sizeof(ASTNode*));
        for (int i = 0; i < sl->field_count; i++) {
            sl->field_names[i]  = ((IdentifierNode*)fl->items[i*2])->name;
            sl->field_values[i] = fl->items[i*2+1];
        }
        free(fl->items); free(fl);
        $$ = (ASTNode*)make_var_decl($1, $2, (ASTNode*)sl);
    }
    /* fixed-size local array: `int buf[16];` is a zero-filled array<int> of
       length 16 (elements are one machine word each, like every array) */
    | type IDENTIFIER LBRACKET expr RBRACKET SEMICOLON {
        FuncCallNode *z = make_func_call("hylian_array_zeros");
        z->args = malloc(sizeof(ASTNode*));
        z->args[0] = $4;
        z->arg_count = 1;
        $$ = (ASTNode*)make_var_decl(make_array_type($1, 0), $2, (ASTNode*)z);
    }
    | type QUESTION IDENTIFIER ASSIGN expr SEMICOLON {
        Type t = $1; t.nullable = 1;
        $$ = (ASTNode*)make_var_decl(t, $3, $5);
    }
    | type QUESTION IDENTIFIER SEMICOLON {
        Type t = $1; t.nullable = 1;
        $$ = (ASTNode*)make_var_decl(t, $3, NULL);
    }
    ;

return_stmt:
    RETURN expr SEMICOLON { $$ = (ASTNode*)make_return($2); }
    | RETURN SEMICOLON    { $$ = (ASTNode*)make_return(NULL); }
    ;

expr:
    NUMBER {
        char buf[32]; sprintf(buf, "%ld", $1);
        $$ = (ASTNode*)make_literal(buf, LIT_INT);
    }
    | FLOAT_LITERAL { $$ = (ASTNode*)make_literal($1, LIT_FLOAT); }
    | STRING_LITERAL { $$ = (ASTNode*)make_literal($1, LIT_STRING); }
    | INTERP_STRING  { $$ = (ASTNode*)make_interp_string($1); }
    | NIL    { $$ = (ASTNode*)make_literal("nullptr", LIT_NIL); }
    | TRUE_LIT  { $$ = (ASTNode*)make_literal("true", LIT_BOOL); }
    | FALSE_LIT { $$ = (ASTNode*)make_literal("false", LIT_BOOL); }
| AMP expr %prec UMINUS { $$ = (ASTNode*)make_unary_op("addrof", $2, 0); }
| STAR expr %prec UMINUS { $$ = (ASTNode*)make_unary_op("deref", $2, 0); }
| VOLATILE STAR expr %prec UMINUS {
    UnaryOpNode *u = (UnaryOpNode*)make_unary_op("deref", $3, 0);
    u->is_volatile = 1;
    $$ = (ASTNode*)u;
}
| ADDROF_FN LPAREN IDENTIFIER RPAREN {
    FuncCallNode *c = make_func_call("__addrof_fn__");
    c->args = malloc(sizeof(ASTNode*));
    c->args[0] = (ASTNode*)make_identifier($3);
    c->arg_count = 1;
    $$ = (ASTNode*)c;
}
    /* array literal */
    | LBRACKET arg_list RBRACKET {
        NodeList* al = (NodeList*)$2;
        $$ = (ASTNode*)make_array_literal(al->items, al->count);
        free(al->items); free(al);
    }
    /* index access */
    | expr LBRACKET expr RBRACKET { $$ = (ASTNode*)make_index($1, $3); }
    /* free function call */
    | IDENTIFIER LPAREN arg_list RPAREN {
        FuncCallNode* c = make_func_call($1);
        NodeList* al=(NodeList*)$3; c->args=al->items; c->arg_count=al->count; free(al);
        $$ = (ASTNode*)c;
    }
    /* generic call with explicit type arguments: max<int>(a, b) */
    | IDENTIFIER GLT type_list GT LPAREN arg_list RPAREN {
        FuncCallNode* c = make_func_call($1);
        NodeList* al=(NodeList*)$6; c->args=al->items; c->arg_count=al->count; free(al);
        TypeList* tl=(TypeList*)$3; c->type_args=tl->items; c->type_arg_count=tl->count; free(tl);
        mono_note_use();
        $$ = (ASTNode*)c;
    }
    | NEW IDENTIFIER GLT type_list GT LPAREN arg_list RPAREN {
        NewNode* n = make_new($2);
        NodeList* al=(NodeList*)$7; n->args=al->items; n->arg_count=al->count; free(al);
        TypeList* tl=(TypeList*)$4; n->type_args=tl->items; n->type_arg_count=tl->count; free(tl);
        mono_note_use();
        $$ = (ASTNode*)n;
    }
    /* closure: fn(int x) -> int { return x + n; } */
    | FN LPAREN param_list RPAREN ARROW type LBRACE stmt_list RBRACE {
        NodeList* pl = (NodeList*)$3; NodeList* sl = (NodeList*)$8;
        $$ = (ASTNode*)make_lambda(pl ? pl->items : NULL, pl ? pl->count : 0, $6, sl->items, sl->count);
        if (pl) free(pl);
        free(sl);
        mono_note_use();
    }
    /* tuple: (a, b) */
    | LPAREN expr COMMA args RPAREN {
        NodeList* rest = (NodeList*)$4;
        ASTNode **elems = malloc((rest->count + 1) * sizeof(ASTNode*));
        elems[0] = $2;
        for (int i = 0; i < rest->count; i++) elems[i+1] = rest->items[i];
        int cnt = rest->count + 1;
        free(rest->items); free(rest);
        mono_note_use();
        $$ = (ASTNode*)make_tuple(elems, cnt);
    }
    /* try f(): unwrap a (T, Error?) result, or return the error from this function */
    | TRY expr %prec UMINUS { $$ = (ASTNode*)make_try($2); }
    /* generic struct literal: Pair<int, str> { first: 1, second: "x" } */
    | IDENTIFIER GLT type_list GT LBRACE field_init_list RBRACE {
        StructLiteralNode *sl = calloc(1, sizeof(StructLiteralNode));
        sl->base.type = NODE_STRUCT_LITERAL; ast_stamp(&sl->base);
        memset(&sl->base.resolved_type, 0, sizeof(Type));
        sl->class_name = $1;
        TypeList* tl=(TypeList*)$3; sl->type_args=tl->items; sl->type_arg_count=tl->count; free(tl);
        mono_note_use();
        NodeList *fl = (NodeList*)$6;
        sl->field_count  = fl->count / 2;
        sl->field_names  = malloc(sl->field_count * sizeof(char*));
        sl->field_values = malloc(sl->field_count * sizeof(ASTNode*));
        for (int i = 0; i < sl->field_count; i++) {
            sl->field_names[i]  = ((IdentifierNode*)fl->items[i*2])->name;
            sl->field_values[i] = fl->items[i*2+1];
        }
        free(fl->items); free(fl);
        $$ = (ASTNode*)sl;
    }
    /* new */
    | NEW IDENTIFIER LPAREN arg_list RPAREN {
        NewNode* n = make_new($2);
        NodeList* al=(NodeList*)$4; n->args=al->items; n->arg_count=al->count; free(al);
        $$ = (ASTNode*)n;
    }
    | IDENTIFIER { $$ = (ASTNode*)make_identifier($1); }
    /* method call */
    | expr DOT IDENTIFIER LPAREN arg_list RPAREN {
        MethodCallNode* c = make_method_call($1, $3);
        NodeList* al=(NodeList*)$5; c->args=al->items; c->arg_count=al->count; free(al);
        $$ = (ASTNode*)c;
    }
    /* generic method call with explicit type arguments: box.map<str>(f) */
    | expr DOT IDENTIFIER GLT type_list GT LPAREN arg_list RPAREN {
        MethodCallNode* c = make_method_call($1, $3);
        NodeList* al=(NodeList*)$8; c->args=al->items; c->arg_count=al->count; free(al);
        TypeList* tl=(TypeList*)$5; c->type_args=tl->items; c->type_arg_count=tl->count; free(tl);
        mono_note_use();
        $$ = (ASTNode*)c;
    }
    /* member access */
    | expr DOT IDENTIFIER { $$ = (ASTNode*)make_member_access($1, $3); }
    /* t.0 / t.1: element access on a tuple (its fields are _0, _1, ...) */
    | expr DOT NUMBER {
        char fname[24]; snprintf(fname, sizeof fname, "_%ld", $3);
        $$ = (ASTNode*)make_member_access($1, strdup(fname));
    }
    /* binary ops */
    | expr PLUS  expr { $$ = (ASTNode*)make_binary_op("+",  $1, $3); }
    | expr MINUS expr { $$ = (ASTNode*)make_binary_op("-",  $1, $3); }
    | expr STAR  expr { $$ = (ASTNode*)make_binary_op("*",  $1, $3); }
    | expr SLASH expr { $$ = (ASTNode*)make_binary_op("/",  $1, $3); }
    | expr MOD   expr { $$ = (ASTNode*)make_binary_op("%",  $1, $3); }
    | expr LT    expr { $$ = (ASTNode*)make_binary_op("<",  $1, $3); }
    | expr GT    expr { $$ = (ASTNode*)make_binary_op(">",  $1, $3); }
    | expr LE    expr { $$ = (ASTNode*)make_binary_op("<=", $1, $3); }
    | expr GE    expr { $$ = (ASTNode*)make_binary_op(">=", $1, $3); }
    | expr EQ    expr { $$ = (ASTNode*)make_binary_op("==", $1, $3); }
    | expr NE    expr { $$ = (ASTNode*)make_binary_op("!=", $1, $3); }
    | expr AND   expr { $$ = (ASTNode*)make_binary_op("&&", $1, $3); }
    | expr OR    expr { $$ = (ASTNode*)make_binary_op("||", $1, $3); }
    /* bitwise binary */
    | expr AMP   expr %prec AMP  { $$ = (ASTNode*)make_binary_op("&",  $1, $3); }
    | expr PIPE  expr { $$ = (ASTNode*)make_binary_op("|",  $1, $3); }
    | expr XOR   expr { $$ = (ASTNode*)make_binary_op("^",  $1, $3); }
    | expr LSHIFT expr { $$ = (ASTNode*)make_binary_op("<<", $1, $3); }
    | expr RSHIFT expr { $$ = (ASTNode*)make_binary_op(">>", $1, $3); }
    /* bitwise unary */
    | TILDE expr      { $$ = (ASTNode*)make_unary_op("~", $2, 0); }
    /* `expr as Type` — postfix cast shorthand, same semantics as cast<T>(expr) */
    | expr AS type %prec AS {
        char *tname = $3.type_arg_count > 0 ? type_class_name(&$3) : ($3.name ? strdup($3.name) : strdup("void"));
        ASTNode *type_node = (ASTNode*)make_literal(tname, LIT_STRING);
        free(tname);
        $$ = (ASTNode*)make_binary_op("cast", $1, type_node);
    }
    /* cast */
    | CAST LT type GT LPAREN expr RPAREN {
        /* Represent as a unary op "cast" carrying the type name in a BinaryOpNode
           with a string literal as the right child (the type name). */
        char *tname = $3.type_arg_count > 0 ? type_class_name(&$3) : ($3.name ? strdup($3.name) : strdup("void"));
        ASTNode *type_node = (ASTNode*)make_literal(tname, LIT_STRING);
        free(tname);
        $$ = (ASTNode*)make_binary_op("cast", $6, type_node);
    }
    | CAST LT ARRAY LT type RSHIFT LPAREN expr RPAREN {
        ASTNode *type_node = (ASTNode*)make_literal("void", LIT_STRING);
        $$ = (ASTNode*)make_binary_op("cast", $8, type_node);
    }
    /* size_of(T) / sizeof(T) - T is any type, including builtin ones like int */
    | SIZE_OF LPAREN type RPAREN {
        FuncCallNode *c = make_func_call("__size_of__");
        c->args = malloc(sizeof(ASTNode*));
        c->args[0] = (ASTNode*)make_identifier($3.type_arg_count > 0 ? type_class_name(&$3)
                                               : ($3.name ? strdup($3.name) : strdup("usize")));
        c->arg_count = 1;
        $$ = (ASTNode*)c;
    }
    /* ternary */
    | expr QUESTION expr COLON expr {
        $$ = (ASTNode*)make_ternary($1, $3, $5);
    }
    /* unary */
    | NOT expr          { $$ = (ASTNode*)make_unary_op("!", $2, 0); }
    | MINUS expr %prec UMINUS { $$ = (ASTNode*)make_unary_op("-", $2, 0); }
    | INC expr          { $$ = (ASTNode*)make_unary_op("++", $2, 0); }
    | DEC expr          { $$ = (ASTNode*)make_unary_op("--", $2, 0); }
    | expr INC          { $$ = (ASTNode*)make_unary_op("++", $1, 1); }
    | expr DEC          { $$ = (ASTNode*)make_unary_op("--", $1, 1); }
    | LPAREN expr RPAREN { $$ = $2; }
    /* struct literal: ClassName { field: value, ... } */
    | IDENTIFIER LBRACE field_init_list RBRACE {
        StructLiteralNode *sl = calloc(1, sizeof(StructLiteralNode));
        sl->base.type = NODE_STRUCT_LITERAL; ast_stamp(&sl->base);
        memset(&sl->base.resolved_type, 0, sizeof(Type));
        sl->class_name = $1;
        NodeList *fl = (NodeList*)$3;
        sl->field_count  = fl->count / 2;
        sl->field_names  = malloc(sl->field_count * sizeof(char*));
        sl->field_values = malloc(sl->field_count * sizeof(ASTNode*));
        for (int i = 0; i < sl->field_count; i++) {
            sl->field_names[i]  = ((IdentifierNode*)fl->items[i*2])->name;
            sl->field_values[i] = fl->items[i*2+1];
        }
        free(fl->items); free(fl);
        $$ = (ASTNode*)sl;
    }
    ;

field_init_list:
    /* empty */ { $$ = list_new(); }
    | IDENTIFIER COLON expr {
        NodeList *l = list_new();
        list_add(l, (ASTNode*)make_identifier($1));
        list_add(l, $3);
        $$ = l;
    }
    | field_init_list COMMA IDENTIFIER COLON expr {
        NodeList *l = (NodeList*)$1;
        list_add(l, (ASTNode*)make_identifier($3));
        list_add(l, $5);
        $$ = l;
    }
    ;

%%
