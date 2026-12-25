# std.os.env

Environment variables, after Go's `os` package. Linux only.

```hylian
include { std.os.env, }

str home = getenv("HOME");           // "" when unset
str? port = lookup_env("PORT");      // nil when unset
if (port) { println(port); }
```
