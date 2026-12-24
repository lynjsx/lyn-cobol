# Editors

`lyncb lsp` reports the mistakes of `lyncb check` while you type, completes names and explains them, in every editor that
speaks the Language Server Protocol.

## Neovim

```lua
vim.filetype.add({ extension = { lyncb = "lyncb" } })
vim.lsp.config("lyncb", { cmd = { "lyncb", "lsp" }, filetypes = { "lyncb" }, root_markers = { "lyn.json" } })
vim.lsp.enable("lyncb")
```

## Helix

```toml
# languages.toml
[language-server.lyncb]
command = "lyncb"
args = ["lsp"]

[[language]]
name = "lyncb"
scope = "source.lyncb"
file-types = ["lyncb"]
roots = ["lyn.json"]
comment-token = "*>"
language-servers = ["lyncb"]
```

## VS Code

The Lyn extension colours `.lyncb`, suggests names, jumps to definitions and shows this language server's errors. It covers
every Lyn language and works in VS Code, Cursor, Windsurf and VSCodium. Download the `.vsix` of its latest `vscode-v…` release
from [lynjsx/lyn-editors](https://github.com/lynjsx/lyn-editors/releases?q=vscode-v&expanded=true) and run "Extensions:
Install from VSIX". Plugins for the other editors are in the same repository.

## While you work

`lyncb serve` compiles again when a file in `ui/`, `lyn.json` or `.env` changes, and the browser loads the new page.
A change in a stylesheet shows without loading the page. A mistake is shown in the browser until it is fixed.
