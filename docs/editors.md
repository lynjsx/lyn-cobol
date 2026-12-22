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

`lyncb serve` compiles again when a file in `src`, `lyn.json` or `.env` changes, and the browser loads the new page.
A change in a stylesheet shows without loading the page. A mistake is shown in the browser until it is fixed.

## Debug in VS Code

`lyncb new` writes a `.vscode` folder with three options for *Run and Debug*. Set a breakpoint in a `.lyncb` file and press F5.

| | |
|---|---|
| Lyn: browser only | starts `lyncb serve` if it doesn't run yet, opens Chrome and stops in events and in what the browser works out again. Port 8080 |
| Lyn: server only | runs the app in the debugger and stops in COBOL: components, server functions, jobs. Open the address yourself. Port 8090 |
| Lyn: full stack (server + browser) | both. Port 8090 |

- The two with a server need the extension *C/C++* from Microsoft, and gdb on Linux. `lyncb` must be in your `PATH`.
- GnuCOBOL makes C first, and the debugger shows the fields as C does: `b_8` and other numbers, with the bytes of the field.
- They run `lyncb serve --debug`: the app is compiled with the lines of your files and runs in one process. It doesn't compile
  again when a file changes: start the debugger again.
- `PERFORM` of a paragraph has no line of its own in the browser. Set the breakpoint in the paragraph.
- A browser breakpoint works only with a development server. With `LYN_ENV=production` the pages have no source map.
- When `lyn.json` names another port, change `url` in `launch.json` as well.
- When the DevTools of that Chrome window are open, both stop at a breakpoint. Close DevTools, or continue in both.

For an app without the folder, make a new one beside it and copy the files:

```bash
lyncb new /tmp/new-app
cp -R /tmp/new-app/.vscode my-app/
```
