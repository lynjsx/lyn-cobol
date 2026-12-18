# Getting started

```bash
make
./bin/lyncb new my-app
./bin/lyncb serve my-app
```

`serve` compiles the app and compiles it again when a file changes; a mistake is shown in the browser.

## The files

| | |
|---|---|
| `lyn.json` | name, `database` (a file, or `:memory:`), `port`, `auth.table` |
| `.env` | secrets and settings, see [Security](security.md) |
| `public/` | files served as they are |
| `src/pages/Index.lyncb` | `/` |
| `src/pages/About.lyncb` | `/about` |
| `src/pages/Layout.lyncb` | goes around every page, which stands at `{children}` |
| `src/pages/NotFound.lyncb` | the 404 page |
| `src/**/*.lyncb` | components and other programs |

## A page with data

```cobol
*> @Route("/products/{sku}")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Product.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-ARGS            PIC X(100) VALUE "[]".
       01 WS-ROW             PIC X(400) VALUE "{}" IS JSON.

       PROCEDURE DIVISION.
           CALL "LYN-PARAM-GET" USING "sku" WS-SKU
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-SKU
           CALL "LYN-DB-ONE" USING "SELECT name, price FROM products WHERE sku = ?" WS-ARGS WS-ROW
           CALL "LYN-PAGE-TITLE" USING "Product"
           RETURN ( <h1>{WS-ROW.name}: {WS-ROW.price}</h1> ).
       END PROGRAM Product.

*> @Init
       IDENTIFICATION DIVISION.
       PROGRAM-ID. MAKE-TABLES.

       PROCEDURE DIVISION.
           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS products (sku TEXT PRIMARY KEY, name TEXT, price REAL);"
           GOBACK.
       END PROGRAM MAKE-TABLES.
```

Values go into SQL through `?` and a JSON list, never by `STRING`.

## Commands

| | |
|---|---|
| `lyncb new <dir>` | a new project; leaves a folder that exists alone |
| `lyncb serve [dir] [--port N] [--host A]` | run it |
| `lyncb check [dir]` | report mistakes |
| `lyncb list [dir]` | pages, endpoints, and the functions a browser may call |
| `lyncb queue:work [dir] [--once]` | run jobs in a process of their own |
| `lyncb queue:stats [dir]`, `lyncb schedule:list [dir]` | what waits, what runs by the clock |
| `lyncb ui:list`, `lyncb ui:add <Name> [dir]` | copy a ready-made component into the app |
| `lyncb lsp` | mistakes while typing, for editors |
