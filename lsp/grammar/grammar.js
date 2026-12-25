/// <reference types="tree-sitter-cli/dsl" />
// @ts-check

module.exports = grammar({
  name: "hylian",

  extras: ($) => [/\s/, $.line_comment, $.block_comment, $.target_annotation],

  word: ($) => $.identifier,

  conflicts: ($) => [
    [$.generic_type, $.identifier_expr],
    [$.identifier_expr, $.call_expr],
    [$.identifier_expr, $.struct_literal_expr],
    [$.fn_type, $.postfix_array_type],
    [$.postfix_ref_type, $.fn_type],
    [$.func_decl, $.method_decl],
    [$.type, $.identifier_expr],
    [$.module_decl, $.func_decl],
    [$.rawptr_type, $.postfix_array_type],
    [$.rawptr_type, $.postfix_ref_type],
    [$.ref_type, $.postfix_array_type],
    [$.ref_type, $.postfix_ref_type],
    [$.interface_decl, $.postfix_ref_type],
    [$.cast_expr, $.binary_expr],
    [$.method_call_expr, $.member_expr],
  ],

  rules: {
    source_file: ($) =>
      repeat(
        choice(
          $.include_stmt,
          $.ccpinclude_stmt,
          $.extern_decl,
          $.extern_link,
          $.module_decl,
          $.module_header,
          $.class_decl,
          $.struct_decl,
          $.union_class_decl,
          $.func_decl,
          $.interface_decl,
          $.static_var_stmt,
          $.const_var_stmt,
          $.static_array_stmt,
          $.enum_decl,
          $.typedef_stmt,
          $.global_var_stmt,
        ),
      ),

    // `typedef int myint;` - a type alias (resolved at parse time by the compiler)
    typedef_stmt: ($) => seq("typedef", field("type", $.type), field("name", $.identifier), ";"),

    // `int counter = 0;` at top level: same as `static int counter = 0;`
    global_var_stmt: ($) =>
      seq(field("type", $.type), field("name", $.identifier), "=", field("value", $.expression), ";"),

    // ── Target annotation ───────────────────────────────────────────────────
    // @target(linux) / @target(macos) — conditional compilation marker.
    // Treated as an extra so it can appear anywhere without breaking parsing.
    target_annotation: (_) =>
      token(seq("@target", "(", /[a-zA-Z_][a-zA-Z0-9_]*/, ")")),

    // ── Comments ────────────────────────────────────────────────────────────
    line_comment: (_) => token(seq("//", /.*/)),
    block_comment: (_) => token(seq("/*", /[^*]*\*+([^/*][^*]*\*+)*/, "/")),

    // ── Includes ────────────────────────────────────────────────────────────
    include_stmt: ($) =>
      seq("include", "{", commaSep($.module_path), optional(","), "}"),

    module_path: ($) => seq($.identifier, repeat(seq(".", $.identifier))),

    ccpinclude_stmt: ($) => seq("ccpinclude", $.string_literal, ";"),

    // `extern int puts(str s);` - a function defined in C
    extern_decl: ($) =>
      seq(
        "extern",
        field("type", $.type),
        optional("?"),
        field("name", $.identifier),
        "(",
        optional(seq($.param, repeat(seq(",", $.param)), optional(seq(",", "...")))),
        ")",
        ";",
      ),

    // `extern link "raylib";`
    extern_link: ($) => seq("extern", "link", $.string_literal, ";"),

    // ── Enum declarations ────────────────────────────────────────────────────
    enum_decl: ($) =>
      seq(
        optional("public"),
        "enum",
        field("name", $.identifier),
        "{",
        commaSep($.enum_variant),
        optional(","),
        "}",
      ),

    enum_variant: ($) =>
      seq(
        field("name", $.identifier),
        optional(seq("=", field("value", $.integer_literal))),
      ),

    // ── Types ───────────────────────────────────────────────────────────────
    type: ($) =>
      prec.right(
        seq(
          choice(
            $.primitive_type,
            $.array_type,
            $.postfix_array_type,
            $.multi_type,
            $.rawptr_type,
            $.ref_type,
            $.postfix_ref_type,
            $.fn_type,
            $.tuple_type,
            $.generic_type,
            $.identifier,
          ),
          optional("?"),
        ),
      ),

    rawptr_type: ($) => seq("*", $.type),
    ref_type: ($) => seq("&", $.type),

    // Postfix reference type: int&  (equivalent to &int)
    postfix_ref_type: ($) => seq($.type, "&"),

    // Generic instantiation: Box<int>, Pair<str, int>
    generic_type: ($) => prec.dynamic(-1, seq($.identifier, "<", commaSep1($.type), ">")),

    // Typed function pointer: fn(int, int) -> int
    // closure: fn(int x) -> int { return x + n; }
    lambda_expr: ($) =>
      seq("fn", "(", optional($.param_list), ")", "->", $.type, $.block),

    fn_type: ($) =>
      seq("fn", "(", optional(commaSep1($.type)), ")", "->", $.type),

    // Tuple type, written as a function's result: (int, Error?)
    tuple_type: ($) => seq("(", $.type, ",", commaSep1($.type), ")"),

    // Template parameters: <T, U>
    type_params: ($) => seq("<", commaSep1(seq($.identifier, optional(seq(":", $.identifier)))), ">"),

    // Explicit type arguments on `new`: new Box<int>(1). (A bare call `max<int>(a, b)` is
    // ambiguous with a comparison for a context-free LR parse; the compiler's lexer decides
    // it, tree-sitter does not try.)
    type_args: ($) => prec.dynamic(-1, seq("<", commaSep1($.type), ">")),

    primitive_type: (_) =>
      choice(
        "int",
        "str",
        "bool",
        "void",
        "float",
        "float32",
        "float64",
        "double",
        "char",
        "byte",
        "Error",
        "usize",
        "isize",
        "int8",
        "int16",
        "int32",
        "int64",
        "uint8",
        "uint16",
        "uint32",
        "uint64",
      ),

    array_type: ($) =>
      seq("array", "<", $.type, optional(seq(",", $.integer_literal)), ">"),

    // Postfix array type: str[]  (equivalent to array<str>)
    postfix_array_type: ($) => seq($.type, "[", "]"),

    multi_type: ($) =>
      seq(
        "multi",
        "<",
        choice(
          seq("any", optional(seq(",", $.integer_literal))),
          seq(
            $.type,
            repeat(seq("|", $.type)),
            optional(seq(",", $.integer_literal)),
          ),
        ),
        ">",
      ),

    // ── Class declarations ───────────────────────────────────────────────────
    class_decl: ($) =>
      seq(
        optional("packed"),
        optional("public"),
        "class",
        field("name", $.identifier),
        optional($.type_params),
        "{",
        optional($.class_body),
        "}",
      ),

    // ── Struct declarations ──────────────────────────────────────────────────
    // `struct Point { int x; int y; int sum() { ... } }`
    // A by-value aggregate: public fields, methods allowed, NO constructor
    // (that's what `class` is for). Shares class_body, so fields and methods
    // parse identically inside either — including methods, which is the whole
    // point of the C++-shaped syntax.
    struct_decl: ($) =>
      seq(
        optional("packed"),
        optional("public"),
        "struct",
        field("name", $.identifier),
        optional($.type_params),
        "{",
        optional($.class_body),
        "}",
      ),

    // ── Union class declarations ─────────────────────────────────────────────
    // `union class Foo { ... }` — all fields share offset 0, size = max field
    union_class_decl: ($) =>
      seq(
        optional("public"),
        "union",
        "class",
        field("name", $.identifier),
        "{",
        optional($.union_class_body),
        "}",
      ),

    union_class_body: ($) => repeat1($.union_field_decl),

    union_field_decl: ($) =>
      seq(
        optional(choice("public", "private")),
        field("type", $.type),
        field("name", $.identifier),
        ";",
      ),

    class_body: ($) => repeat1($.class_member),

    class_member: ($) =>
      choice($.ctor_decl, $.field_decl, $.method_decl, $.interface_decl),

    ctor_decl: ($) =>
      seq(
        field("name", $.identifier),
        "(",
        optional($.param_list),
        ")",
        $.block,
      ),

    field_decl: ($) =>
      seq(
        optional(choice("public", "private")),
        field("type", $.type),
        field("name", $.identifier),
        ";",
      ),

    method_decl: ($) =>
      seq(
        optional("public"),
        optional("naked"),
        field("return_type", $.type),
        optional("?"),
        field("name", $.identifier),
        optional($.type_params),
        "(",
        optional($.param_list),
        ")",
        $.block,
      ),

    // ── Function declarations ────────────────────────────────────────────────
    func_decl: ($) =>
      seq(
        // `static` = file-private helper (`static int _helper(int x) { ... }`);
        // the compiler takes `static` or `public`, not both
        optional(choice($.static, "public")),
        optional("naked"),
        field("return_type", $.type),
        optional("?"),
        field("name", $.identifier),
        optional($.type_params),
        "(",
        optional($.param_list),
        ")",
        $.block,
      ),

    // ── Parameters ──────────────────────────────────────────────────────────
    param_list: ($) => commaSep1($.param),

    param: ($) =>
      choice(
        seq(field("type", $.type), field("name", $.identifier),
            optional(seq("=", field("default", $.expression)))),
        seq(field("name", $.identifier), ":", field("type", $.type)),
      ),

    // ── Block / statements ──────────────────────────────────────────────────
    block: ($) => seq("{", repeat($.statement), "}"),

    statement: ($) =>
      choice(
        $.var_decl_stmt,
        $.declare_assign_stmt,
        $.destructure_stmt,
        $.assign_stmt,
        $.compound_assign_stmt,
        $.target_compound_assign_stmt,
        $.member_assign_stmt,
        $.index_assign_stmt,
        $.return_stmt,
        $.if_stmt,
        $.while_stmt,
        $.for_stmt,
        $.for_in_stmt,
        $.for_range_stmt,
        $.do_while_stmt,
        $.local_array_stmt,
        $.switch_stmt,
        $.break_stmt,
        $.continue_stmt,
        $.defer_stmt,
        $.asm_block,
        $.unsafe_block,
        $.volatile_write_stmt,
        $.volatile_read_stmt,
        $.deref_write_stmt,
        $.static_var_stmt /* function-local statics */,
        $.const_var_stmt,
        $.static_array_stmt,
        $.expr_stmt,
      ),

    var_decl_stmt: ($) =>
      seq(
        field("type", $.type),
        optional("?"),
        field("name", $.identifier),
        optional(seq("=", field("value", $.expression))),
        ";",
      ),

    declare_assign_stmt: ($) =>
      seq(field("name", $.identifier), ":=", field("value", $.expression), ";"),

    // `v, err := f();` - one name per tuple element (`_` skips one)
    destructure_stmt: ($) =>
      seq(
        field("name", $.identifier),
        repeat1(seq(",", field("name", $.identifier))),
        ":=",
        field("value", $.expression),
        ";",
      ),

    assign_stmt: ($) =>
      seq(field("name", $.identifier), "=", field("value", $.expression), ";"),

    compound_assign_stmt: ($) =>
      seq(
        field("name", $.identifier),
        field("op", $.compound_op),
        field("value", $.expression),
        ";",
      ),

    compound_op: (_) =>
      choice("+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "|=", "^="),

    // p.x += 1;   a[i] <<= 2;   *ptr |= 4;
    target_compound_assign_stmt: ($) =>
      seq(
        field("target", choice($.member_expr, $.index_expr, $.deref_expr)),
        field("op", $.compound_op),
        field("value", $.expression),
        ";",
      ),

    // `int buf[16];` - a zero-filled local array
    local_array_stmt: ($) =>
      seq(
        field("type", $.type),
        field("name", $.identifier),
        "[",
        field("size", $.expression),
        "]",
        ";",
      ),

    do_while_stmt: ($) =>
      seq("do", $.block, "while", "(", field("condition", $.expression), ")", ";"),

    // for (i in 0..10) / for (i in 0..=10)
    for_range_stmt: ($) =>
      seq(
        "for",
        "(",
        field("variable", $.identifier),
        "in",
        field("start", $.expression),
        choice("..", "..="),
        field("end", $.expression),
        ")",
        $.block,
      ),

    member_assign_stmt: ($) =>
      seq(
        field("object", $.expression),
        ".",
        field("member", $.identifier),
        "=",
        field("value", $.expression),
        ";",
      ),

    index_assign_stmt: ($) =>
      seq(
        field("object", $.expression),
        "[",
        field("index", $.expression),
        "]",
        "=",
        field("value", $.expression),
        ";",
      ),

    // One value only: several results go in a tuple expression, `return (a, b);`
    return_stmt: ($) => seq("return", optional($.expression), ";"),

    if_stmt: ($) =>
      seq(
        "if",
        "(",
        field("condition", $.expression),
        ")",
        field("then", $.block),
        optional(seq("else", field("else", choice($.block, $.if_stmt)))),
      ),

    while_stmt: ($) =>
      seq("while", "(", field("condition", $.expression), ")", $.block),

    for_stmt: ($) =>
      seq(
        "for",
        "(",
        optional($.for_init),
        ";",
        optional($.expression),
        ";",
        optional($.for_init),
        ")",
        $.block,
      ),

    for_init: ($) =>
      choice(
        seq($.type, $.identifier, "=", $.expression),
        seq($.type, $.identifier),
        seq($.identifier, "=", $.expression),
        seq($.identifier, choice("++", "--")),
        seq(choice("++", "--"), $.identifier),
        seq($.identifier, $.compound_op, $.expression),
      ),

    for_in_stmt: ($) =>
      seq(
        "for",
        "(",
        optional("&"),
        field("variable", $.identifier),
        "in",
        field("collection", $.expression),
        ")",
        $.block,
      ),

    // ── Switch ───────────────────────────────────────────────────────────────
    switch_stmt: ($) =>
      seq(
        "switch",
        "(",
        field("subject", $.expression),
        ")",
        "{",
        repeat($.switch_arm),
        "}",
      ),

    switch_arm: ($) =>
      choice(
        seq("case", field("value", $.expression), ":", $.block),
        seq("default", ":", $.block),
      ),

    // ── Unsafe block ─────────────────────────────────────────────────────────
    unsafe_block: ($) => seq("unsafe", "{", repeat($.statement), "}"),

    // ── Volatile ─────────────────────────────────────────────────────────────
    volatile_write_stmt: ($) =>
      seq(
        "volatile",
        "*",
        field("ptr", $.expression),
        "=",
        field("value", $.expression),
        ";",
      ),

    volatile_read_stmt: ($) =>
      seq("volatile", "*", field("ptr", $.expression), ";"),

    // Plain pointer write: *ptr = val;
    deref_write_stmt: ($) =>
      seq(
        "*",
        field("ptr", $.expression),
        "=",
        field("value", $.expression),
        ";",
      ),

    // ── Modifier keywords / Static & const globals ─────────────────────────
    static: (_) => "static",
    const: (_) => "const",
    naked: (_) => "naked",
    packed: (_) => "packed",
    public: (_) => "public",
    private: (_) => "private",
    extern: (_) => "extern",

    static_var_stmt: ($) =>
      seq(
        optional("public"),
        $.static,
        field("type", $.type),
        field("name", $.identifier),
        optional(seq("=", field("value", $.expression))),
        ";",
      ),

    const_var_stmt: ($) =>
      seq(
        optional("public"),
        $.const,
        field("type", $.type),
        field("name", $.identifier),
        "=",
        field("value", $.expression),
        ";",
      ),

    static_array_stmt: ($) =>
      seq(
        optional("public"),
        $.static,
        field("type", $.type),
        field("name", $.identifier),
        "[",
        field("size", $.integer_literal),
        "]",
        ";",
      ),

    asm_block: ($) =>
      choice(
        seq("asm", "{", field("body", $.asm_content), "}"),
        seq("asm{", field("body", $.asm_content), "}"),
      ),

    asm_content: (_) => token(repeat(/[^}]/)),

    break_stmt: (_) => seq("break", ";"),
    continue_stmt: (_) => seq("continue", ";"),
    defer_stmt: ($) =>
      seq("defer", choice(seq($.expression, ";"), $.block)),

    expr_stmt: ($) => seq($.expression, ";"),

    // ── Expressions ──────────────────────────────────────────────────────────
    expression: ($) =>
      choice(
        $.ternary_expr,
        $.binary_expr,
        $.unary_expr,
        $.postfix_expr,
        $.call_expr,
        $.method_call_expr,
        $.member_expr,
        $.index_expr,
        $.new_expr,
        $.array_literal,
        $.interp_string,
        $.string_literal,
        $.float_literal,
        $.integer_literal,
        $.char_literal,
        $.bool_literal,
        $.nil_literal,
        $.lambda_expr,
        $.identifier_expr,
        $.paren_expr,
        $.tuple_expr,
        $.try_expr,
        $.volatile_read_expr,
        $.cast_expr,
        $.as_cast_expr,
        $.size_of_expr,
        $.struct_literal_expr,
        $.addrof_fn_expr,
        $.addrof_expr,
        $.deref_expr,
      ),

    paren_expr: ($) => seq("(", $.expression, ")"),

    // ── Ternary conditional ─────────────────────────────────────────────────
    // condition ? true_expr : false_expr
    ternary_expr: ($) =>
      prec.right(
        1,
        seq(
          field("condition", $.expression),
          "?",
          field("then", $.expression),
          ":",
          field("else", $.expression),
        ),
      ),

    // (a, b) - a tuple value
    tuple_expr: ($) =>
      seq("(", $.expression, ",", commaSep1($.expression), ")"),

    // try f() - unwrap a (T, Error?) or return the error from this function
    try_expr: ($) => prec(7, seq("try", field("operand", $.expression))),

    binary_expr: ($) =>
      choice(
        prec.left(1, seq($.expression, "||", $.expression)),
        prec.left(2, seq($.expression, "&&", $.expression)),
        prec.left(3, seq($.expression, choice("==", "!="), $.expression)),
        prec.left(
          4,
          seq($.expression, choice("<", ">", "<=", ">="), $.expression),
        ),
        prec.left(4, seq($.expression, "|", $.expression)),
        prec.left(4, seq($.expression, "^", $.expression)),
        prec.left(4, seq($.expression, "&", $.expression)),
        prec.left(5, seq($.expression, choice("<<", ">>"), $.expression)),
        prec.left(5, seq($.expression, choice("+", "-"), $.expression)),
        prec.left(6, seq($.expression, choice("*", "/", "%"), $.expression)),
      ),

    unary_expr: ($) =>
      prec(
        7,
        seq(
          field("op", choice("!", "-", "++", "--", "~")),
          field("operand", $.expression),
        ),
      ),

    volatile_read_expr: ($) =>
      prec(7, seq("volatile", "*", field("ptr", $.expression))),

    cast_expr: ($) =>
      prec(
        9,
        seq(
          "cast",
          "<",
          field("target_type", $.type),
          ">",
          "(",
          field("expr", $.expression),
          ")",
        ),
      ),

    as_cast_expr: ($) =>
      prec.left(
        8,
        seq(field("expr", $.expression), "as", field("target_type", $.type)),
      ),

    size_of_expr: ($) =>
      prec(9, seq(choice("size_of", "sizeof"), "(", field("type_name", $.type), ")")),

    addrof_fn_expr: ($) =>
      prec(
        9,
        seq(
          choice("addrof_fn", "adrof_fn"),
          "(",
          field("function", $.identifier),
          ")",
        ),
      ),

    addrof_expr: ($) => prec(7, seq("&", field("operand", $.expression))),

    deref_expr: ($) => prec(7, seq("*", field("operand", $.expression))),

    postfix_expr: ($) =>
      prec(
        8,
        seq(field("operand", $.expression), field("op", choice("++", "--"))),
      ),

    call_expr: ($) =>
      prec(
        9,
        seq(
          field("function", $.identifier),
          "(",
          field("args", optional($.arg_list)),
          ")",
        ),
      ),

    method_call_expr: ($) =>
      prec(
        9,
        seq(
          field("object", $.expression),
          ".",
          field("method", $.identifier),
          optional($.type_args),
          "(",
          field("args", optional($.arg_list)),
          ")",
        ),
      ),

    member_expr: ($) =>
      prec(
        9,
        seq(field("object", $.expression), ".", field("member", choice($.identifier, $.integer_literal))),
      ),

    index_expr: ($) =>
      prec(
        9,
        seq(
          field("object", $.expression),
          "[",
          field("index", $.expression),
          "]",
        ),
      ),

    new_expr: ($) =>
      seq("new", field("class", $.identifier), optional($.type_args), "(", optional($.arg_list), ")"),

    struct_literal_expr: ($) =>
      prec(
        9,
        seq(
          field("class", $.identifier),
          "{",
          optional($.field_init_list),
          "}",
        ),
      ),

    field_init_list: ($) =>
      commaSep1(
        seq(field("name", $.identifier), ":", field("value", $.expression)),
      ),

    arg_list: ($) => commaSep1($.expression),

    array_literal: ($) => seq("[", optional($.arg_list), "]"),

    interp_string: (_) =>
      token(
        seq(
          '"',
          repeat(choice(/[^"\\{]/, /\\[\s\S]/, seq("{{", /[^}]*/, "}}"))),
          '"',
        ),
      ),

    string_literal: (_) =>
      token(seq('"', repeat(choice(/[^"\\]/, /\\[\s\S]/)), '"')),

    float_literal: (_) =>
      token(
        choice(
          seq(/[0-9][0-9_]*/, ".", /[0-9][0-9_]*/, optional(/[eE][+-]?[0-9]+/)),
          seq(/[0-9][0-9_]*/, /[eE][+-]?[0-9]+/),
        ),
      ),

    integer_literal: (_) =>
      token(
        choice(
          /0[xX][0-9a-fA-F][0-9a-fA-F_]*/,
          /0[bB][01][01_]*/,
          /0[oO][0-7][0-7_]*/,
          /[0-9][0-9_]*/,
        ),
      ),

    // 'a'  '\n'  '\x41' - an int holding the byte value
    char_literal: (_) => token(/'([^\\'\n]|\\x[0-9a-fA-F]{1,2}|\\.)'/),

    bool_literal: (_) => choice("true", "false"),

    nil_literal: (_) => choice("nil", "null"),

    identifier_expr: ($) => $.identifier,

    identifier: (_) => token(/[a-zA-Z_][a-zA-Z0-9_]*/),

    // ── Module declarations ──────────────────────────────────────────────────
    // module name { ... } — groups public functions and static vars
    module_decl: ($) =>
      seq(
        "module",
        field("name", $.module_path),
        "{",
        repeat($.module_member),
        "}",
      ),

    // module name  — header-only declaration (used in .hyi files)
    module_header: ($) => seq("module", field("name", $.module_path)),

    module_member: ($) =>
      choice(
        $.func_decl,
        $.interface_decl,
        $.static_var_stmt,
        $.const_var_stmt,
        $.static_array_stmt,
      ),

    // ── Interface declarations (.hyi files) ──────────────────────────────────
    // fn name(param: type, ...) -> type
    // fn name(param: type, ...)
    interface_decl: ($) =>
      seq(
        optional("public"),
        "fn",
        field("name", $.identifier),
        "(",
        optional($.param_list),
        ")",
        optional(seq("->", field("return_type", $.type))),
      ),
  },
});

function commaSep1(rule) {
  return seq(rule, repeat(seq(",", rule)));
}

function commaSep(rule) {
  return optional(commaSep1(rule));
}
