# Getting started

You need GnuCOBOL 3.1.2 or later, a C11 compiler and SQLite 3:

```bash
brew install gnucobol                                              # macOS
sudo apt-get install gnucobol3 libsqlite3-dev build-essential      # Ubuntu, Debian
```

```bash
git clone https://github.com/lynjsx/lyn-cobol && cd lyn-cobol
make
./bin/lyncb new my-app
./bin/lyncb serve my-app
```

Open http://127.0.0.1:8080. The guides write `lyncb` for `./bin/lyncb`: put `bin` into your `PATH`, or make a link to it.

`serve` compiles the app and compiles it again when a file changes. A mistake is shown in the terminal and in the
browser, [on this computer only](security.md#in-development).

## The files

| | |
|---|---|
| `lyn.json` | name, `database`, `port`, folders, `auth.table` |
| `.env` | secrets and settings, see [Security](security.md) |
| `public/` | files served as they are |
| `ui/pages/Index.lyncb` | `/` |
| `ui/pages/About.lyncb` | `/about` |
| `ui/pages/Layout.lyncb` | goes around every page, which stands at `{children}` |
| `ui/pages/NotFound.lyncb` | the 404 page |
| `ui/components/` | components |
| `ui/**/*.lyncb` | other programs |
| `database/app.sqlite` | the database; `database/migrations/` |

Every folder and key is in [Project structure and lyn.json](project-structure.md).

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

## Next

- [Pages and addresses](pages.md), [Components](components.md), [Server functions](server-functions.md)
- [Database](database.md), [Signing in](auth.md), [Every command](cli.md), [Project structure](project-structure.md)
- Four whole apps are in `examples/`: `./bin/lyncb serve examples/kanban`
