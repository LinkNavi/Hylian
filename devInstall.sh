#!/usr/bin/env bash
# ─────────────────────────────────────────────────────────────────────────────
# devInstall.sh — Hylian toolchain installer
#
# Installs:
#   /usr/local/bin/hylian               — compiler binary

#   /usr/local/lib/hylian/std/          — stdlib .hy (and .hyi/.o if present)
#   /usr/local/lib/hylian/std/platform/ — platform files (linux, kernel, limine…)

#
# Usage:
#   ./devInstall.sh               Install (may prompt for sudo)
#   ./devInstall.sh --uninstall   Remove everything installed by this script
#   ./devInstall.sh --prefix DIR  Install under DIR instead of /usr/local
#   ./devInstall.sh --no-build    Skip building; use existing ./hylian binary
#   ./devInstall.sh --verbose     Print every command before running it
# ─────────────────────────────────────────────────────────────────────────────

set -e
cd "$(dirname "$0")"

# ── Colours ───────────────────────────────────────────────────────────────────

if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
    RED='\033[0;31m' GREEN='\033[0;32m' YELLOW='\033[1;33m'
    CYAN='\033[0;36m' BOLD='\033[1m' DIM='\033[2m' NC='\033[0m'
else
    RED='' GREEN='' YELLOW='' CYAN='' BOLD='' DIM='' NC=''
fi

ok()   { echo -e "  ${GREEN}✓${NC}  $*"; }
fail() { echo -e "  ${RED}✗${NC}  $*" >&2; }
info() { echo -e "  ${CYAN}→${NC}  $*"; }
warn() { echo -e "  ${YELLOW}!${NC}  $*"; }
dim()  { echo -e "  ${DIM}$*${NC}"; }
step() { echo -e "\n${BOLD}${CYAN}══  $*${NC}"; }

header() {
    echo -e "${BOLD}${CYAN}"
    echo "  ██╗  ██╗██╗   ██╗██╗     ██╗ █████╗ ███╗  ██╗"
    echo "  ██║  ██║╚██╗ ██╔╝██║     ██║██╔══██╗████╗ ██║"
    echo "  ███████║ ╚████╔╝ ██║     ██║███████║██╔██╗██║"
    echo "  ██╔══██║  ╚██╔╝  ██║     ██║██╔══██║██║╚████║"
    echo "  ██║  ██║   ██║   ███████╗██║██║  ██║██║ ╚███║"
    echo "  ╚═╝  ╚═╝   ╚═╝   ╚══════╝╚═╝╚═╝  ╚═╝╚═╝  ╚══╝"
    echo -e "${NC}"
}

# ── Defaults ──────────────────────────────────────────────────────────────────

PREFIX="/usr/local"
UNINSTALL=0
NO_BUILD=0
VERBOSE=0

# ── Argument parsing ──────────────────────────────────────────────────────────

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix)        shift; PREFIX="${1%/}" ;;
        --prefix=*)      PREFIX="${1#--prefix=}"; PREFIX="${PREFIX%/}" ;;
        --uninstall)     UNINSTALL=1 ;;
        --no-build)      NO_BUILD=1 ;;
        --verbose|-v)    VERBOSE=1 ;;
        --help|-h)
            echo "Usage: $0 [--prefix DIR] [--uninstall] [--no-build] [--verbose]"
            exit 0
            ;;
        *)
            fail "Unknown option: $1"
            echo "  Run '$0 --help' for usage."
            exit 1
            ;;
    esac
    shift
done

BIN_DIR="${PREFIX}/bin"
LIB_DIR="${PREFIX}/lib/hylian"
STD_DIR="${LIB_DIR}/std"
PLATFORM_DIR="${STD_DIR}/platform"

# ── Sudo helper ───────────────────────────────────────────────────────────────

# maybe_sudo CHECK_PATH -- COMMAND [ARGS...]
#   Runs COMMAND with sudo if CHECK_PATH (or its first existing ancestor) is
#   not writable by the current user.  The "--" sentinel separates the check
#   path from the actual command so $1 is never passed to the command.
maybe_sudo() {
    local check="$1"; shift   # consume check path
    shift                     # consume "--" sentinel
    # walk up to first existing ancestor
    local probe="$check"
    while [ ! -e "$probe" ]; do
        probe="$(dirname "$probe")"
    done
    if [ -w "$probe" ]; then
        "$@"
    else
        sudo "$@"
    fi
}

run() {
    [ "$VERBOSE" -eq 1 ] && dim "$ $*"
    "$@"
}

# ─────────────────────────────────────────────────────────────────────────────
# Uninstall
# ─────────────────────────────────────────────────────────────────────────────

if [ "$UNINSTALL" -eq 1 ]; then
    header
    step "Uninstalling Hylian from ${PREFIX}"

    removed=0
  

    if [ -d "$LIB_DIR" ]; then
        maybe_sudo "$LIB_DIR" -- rm -rf "$LIB_DIR"
        ok "Removed $LIB_DIR"
        removed=$((removed + 1))
    fi

    if [ "$removed" -eq 0 ]; then
        warn "Nothing found to uninstall under ${PREFIX}"
    else
        echo ""
        ok "Uninstall complete."
    fi
    exit 0
fi

# ─────────────────────────────────────────────────────────────────────────────
# Install
# ─────────────────────────────────────────────────────────────────────────────

header
echo -e "  ${BOLD}Installing Hylian to ${PREFIX}${NC}"

# ── Step 1: Build ─────────────────────────────────────────────────────────────

if [ "$NO_BUILD" -eq 0 ]; then
    step "Building compiler & runtime"

    build_args=""
    [ "$VERBOSE" -eq 1 ] && build_args="--verbose"

    if [ -f "./build.sh" ]; then
        bash ./build.sh $build_args
    else
        info "build.sh not found — building inline"
        (
            cd compiler
            bison -d parser.y 2>/dev/null
            flex lexer.l 2>/dev/null
           gcc lex.yy.c parser.tab.c ast.c diag.c ir.c ir_to_mir.c lower.c opt.c codegen_hygen.c typecheck.c mono.c loader.c compiler.c \
  -I../hygen/libhymir/include -I../hygen/libhyregalloc/include -I../hygen/libhyx64/include -I../hygen/libhyobj/include -I../hygen/libhyopt/include \
  ../hygen/build/libhyopt/libhyopt.a ../hygen/build/libhymir/libhymir.a ../hygen/build/libhyregalloc/libhyregalloc.a \
  ../hygen/build/libhyx64/libhyx64.a ../hygen/build/libhyobj/libhyobj.a \
  -o ../hylian        )
        if [ $? -ne 0 ]; then
            fail "Compiler build failed — aborting install."
            exit 1
        fi
        ok "Compiler built"
    fi
else
    step "Skipping build (--no-build)"
    if [ ! -f "./hylian" ]; then
        fail "No ./hylian binary found and --no-build was passed."
        fail "Run ./build.sh first, or omit --no-build."
        exit 1
    fi
    ok "Using existing ./hylian binary"
fi

# ── Step 2: Verify build artifacts ────────────────────────────────────────────

step "Verifying build artifacts"

if [ ! -f "./hylian" ]; then
    fail "Compiler binary './hylian' not found."
    fail "Run ./build.sh before installing."
    exit 1
fi
ok "Compiler binary: ./hylian"

if [ ! -d "./stdlib" ]; then
    fail "Stdlib directory './stdlib' not found."
    exit 1
fi

# Count all .hy source files across the whole ./stdlib tree (includes
# nested dirs like stdlib/os/ and stdlib/platform/)
hy_count=$(find ./stdlib -name "*.hy" 2>/dev/null | wc -l | tr -d ' ')

if [ "$hy_count" -eq 0 ]; then
    fail "No .hy files found in ./stdlib/"
    exit 1
fi
ok "Stdlib sources: ${hy_count} .hy files"



# ── Step 3: Create directories ────────────────────────────────────────────────

step "Creating directories"

for d in \
    "$BIN_DIR" \
    "$STD_DIR" \
    "$PLATFORM_DIR" \
    "$STD_DIR/os" \
    "$STD_DIR/networking"
do
    if [ ! -d "$d" ]; then
        maybe_sudo "$PREFIX" -- mkdir -p "$d"
        ok "Created $d"
    else
        dim "exists  $d"
    fi
done

# ── Step 4: Install compiler binary ───────────────────────────────────────────

step "Installing compiler"

maybe_sudo "$BIN_DIR" -- cp ./hylian "${BIN_DIR}/hylian"
maybe_sudo "$BIN_DIR" -- chmod 755   "${BIN_DIR}/hylian"
ok "hylian  →  ${BIN_DIR}/hylian"

# ── Step 5: Install stdlib ────────────────────────────────────────────────────
#
# ./stdlib/ now holds the whole standard library tree, including the
# platform-specific files under ./stdlib/platform/ (e.g. linux_x86_64.hy).
# We walk it once and mirror the relative paths into STD_DIR, so
# stdlib/platform/linux_x86_64.hy lands at std/platform/linux_x86_64.hy —
# i.e. exactly at PLATFORM_DIR, with no separate platform-copy step needed.

step "Installing stdlib"

hy_copied=0
hyi_copied=0
o_copied=0
ld_copied=0

while IFS= read -r -d '' src; do
    rel="${src#./stdlib/}"
    dest="${STD_DIR}/${rel}"
    dest_dir="$(dirname "$dest")"

    if [ ! -d "$dest_dir" ]; then
        maybe_sudo "$STD_DIR" -- mkdir -p "$dest_dir"
    fi

    maybe_sudo "$dest_dir" -- cp "$src" "$dest"
    [ "$VERBOSE" -eq 1 ] && dim "std  $rel"

    case "$src" in
        *.hy)  hy_copied=$((hy_copied + 1)) ;;
        *.hyi) hyi_copied=$((hyi_copied + 1)) ;;
        *.o)   o_copied=$((o_copied + 1)) ;;
        *.ld)  ld_copied=$((ld_copied + 1)) ;;
    esac
done < <(find ./stdlib -type f \( -name "*.hy" -o -name "*.hyi" -o -name "*.o" -o -name "*.ld" \) -print0)

ok "Copied ${hy_copied} .hy source files → ${STD_DIR}"
[ "$hyi_copied" -gt 0 ] && ok "Copied ${hyi_copied} .hyi interface files → ${STD_DIR}"
[ "$o_copied" -gt 0 ]   && ok "Copied ${o_copied} .o object files → ${STD_DIR}"
[ "$ld_copied" -gt 0 ]  && ok "Copied ${ld_copied} linker scripts → ${PLATFORM_DIR}"

if [ ! -d "./stdlib/platform" ] || [ -z "$(find ./stdlib/platform -type f 2>/dev/null)" ]; then
    warn "No platform files found in ./stdlib/platform/"
fi

# ── Step 6: Build & install kernel-dev runtime objects ────────────────────────
#
# runtime/platform/{limine,kernel}.c are freestanding runtime support objects
# for `--freestanding --target limine` (and the older non-Limine `kernel`
# target) - not part of ./stdlib, so the walk above never sees them. zora's
# HylianBuilder looks for limine.o/limine.ld at exactly ${PLATFORM_DIR}, so a
# kernel target can't link without this step.

step "Building kernel-dev runtime objects"

KERNEL_CFLAGS="-ffreestanding -fno-stack-protector -fno-stack-check -mno-red-zone -mcmodel=kernel -fno-pic"

if [ -f "./runtime/platform/limine.c" ]; then
    if gcc -c ./runtime/platform/limine.c -o ./runtime/platform/limine.o $KERNEL_CFLAGS; then
        maybe_sudo "$PLATFORM_DIR" -- cp ./runtime/platform/limine.o "${PLATFORM_DIR}/limine.o"
        maybe_sudo "$PLATFORM_DIR" -- cp ./runtime/platform/limine.ld "${PLATFORM_DIR}/limine.ld"
        ok "Limine runtime support  →  ${PLATFORM_DIR}/{limine.o,limine.ld}"
    else
        fail "Failed to compile runtime/platform/limine.c"
    fi
else
    warn "runtime/platform/limine.c not found - skipping Limine runtime support"
fi

if [ -f "./runtime/platform/kernel.c" ]; then
    if gcc -c ./runtime/platform/kernel.c -o ./runtime/platform/kernel.o $KERNEL_CFLAGS; then
        maybe_sudo "$PLATFORM_DIR" -- cp ./runtime/platform/kernel.o "${PLATFORM_DIR}/kernel.o"
        ok "Non-Limine kernel runtime support  →  ${PLATFORM_DIR}/kernel.o"
    else
        fail "Failed to compile runtime/platform/kernel.c"
    fi
fi

# `include { std.kernel }` resolves against <inst_std>/kernel.hyi for an
# installed toolchain (compiler.c's candidate 5) - without this, hhdm_offset/
# memmap_*/read_cr/write_cr/save_regs/etc. fail typecheck as undefined
# functions for any kernel project outside the Hylian source tree itself.
if [ -f "./stdlib/kernel.hyi" ]; then
    maybe_sudo "$STD_DIR" -- cp ./stdlib/kernel.hyi "${STD_DIR}/kernel.hyi"
    ok "std.kernel interface  →  ${STD_DIR}/kernel.hyi"
fi


# ── Step 7: Smoke test ────────────────────────────────────────────────────────

step "Smoke test"

if command -v hylian >/dev/null 2>&1; then
    ok "hylian is in PATH  ($(command -v hylian))"
else
    warn "hylian not found in PATH"
    warn "Add this to your shell profile:  export PATH=\"\$PATH:${BIN_DIR}\""
fi



# Quick sanity: make sure the platform directory was actually populated
if [ -n "$(find "${PLATFORM_DIR}" -type f 2>/dev/null)" ]; then
    ok "Platform files present at ${PLATFORM_DIR}"
else
    warn "Platform directory appears empty: ${PLATFORM_DIR}"
    warn "Check that ./stdlib/platform/ contains files, then re-run install."
fi

# ── Done ──────────────────────────────────────────────────────────────────────

echo ""
echo -e "${BOLD}${GREEN}══════════════════════════════════════════${NC}"
echo -e "${BOLD}${GREEN}  Hylian installed successfully!${NC}"
echo -e "${BOLD}${GREEN}══════════════════════════════════════════${NC}"
echo ""
echo -e "  Compiler:   ${CYAN}${BIN_DIR}/hylian${NC}"

echo -e "  Stdlib:     ${CYAN}${STD_DIR}${NC}"
echo -e "  Platforms:  ${CYAN}${PLATFORM_DIR}${NC}"
echo ""

if ! echo "$PATH" | tr ':' '\n' | grep -qx "${BIN_DIR}"; then
    warn "${BIN_DIR} is not in your PATH."
    echo  "  Add this to your shell profile:"
    echo -e "    ${DIM}export PATH=\"\$PATH:${BIN_DIR}\"${NC}"
    echo ""
fi



