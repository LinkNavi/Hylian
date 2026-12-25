# Editor Setup: Neovim

[`hylian.nvim`](https://github.com/LinkNavi/hylian.nvim) gives Neovim the `.hy`
filetype, tree-sitter highlighting and the Hylian language server
(`hylian-lsp`: diagnostics, hover, completion).

**Requires:** Neovim 0.11+, [lazy.nvim](https://github.com/folke/lazy.nvim),
nvim-treesitter (`main` branch), [mason.nvim](https://github.com/mason-org/mason.nvim),
and a C compiler (the parser is built on first use). Prebuilt `hylian-lsp`
binaries are Linux x86_64 only.

## Setup

1. Add the plugin and the Hylian Mason registry to your lazy.nvim specs:

   ```lua
   {
     "LinkNavi/hylian.nvim",
     lazy = false, -- needed if your distro (e.g. NvChad) sets lazy = true by default
     dependencies = { "nvim-treesitter/nvim-treesitter", "mason-org/mason.nvim" },
   },
   {
     "mason-org/mason.nvim",
     opts = {
       registries = {
         "github:mason-org/mason-registry",     -- keep the default registry
         "github:LinkNavi/hylian-registry",
       },
     },
   },
   ```

   If you already set `registries`, just add the `hylian-registry` line to your list.

2. Restart Neovim.
3. Open a `.hy` file. The first time, the plugin installs `hylian-lsp` through
   Mason and builds the tree-sitter parser (this can take a moment).

## Check it works

- `:checkhealth vim.lsp` — a `hylian` client should be attached to the buffer.
- `:Mason` — `hylian-lsp` should be listed as installed.
- `:InspectTree` — shows the tree-sitter parse of the buffer.

## Updating

`:MasonUpdate` refreshes the registry; then update `hylian-lsp` from `:Mason`.
`:TSUpdate` rebuilds the parser.

## Troubleshooting

- **"add github:LinkNavi/hylian-registry to Mason's registries"** — the registry
  line is missing from step 1.
- **No highlighting** — run `:TSInstall hylian`; it needs a C compiler on `PATH`.
- **Manual install** — put a `hylian-lsp` binary on your `PATH` (build it with
  `lsp/build.sh`) and the plugin will use it instead of Mason.
