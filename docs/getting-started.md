# Getting started

## What the machine needs

git, GnuCOBOL 3.1.2 or later, a C compiler, `make` and SQLite 3 with its header:

```bash
sudo apt install git gnucobol3 build-essential libsqlite3-dev     # Ubuntu, Debian
xcode-select --install && brew install gnucobol                   # macOS
```

A server that runs an app needs them, too.

## The first app

```bash
git clone https://github.com/lynjsx/lyn-cobol
make -C lyn-cobol
export PATH="$PWD/lyn-cobol/bin:$PATH"
lyncb new my-app
cd my-app
lyncb migrate
lyncb serve
```

Open http://127.0.0.1:8080, and sign up at http://127.0.0.1:8080/register. [Studio](studio.md), the developer's tools, is at
http://127.0.0.1:8080/_lyn/studio.

The line with `export` counts in this terminal only: put it into `~/.profile` (`~/.zprofile` on macOS) with the whole path, or
copy or link `lyn-cobol/bin/lyncb` into a folder of your `PATH`. It is one file and needs nothing else from its folder. Make apps
beside `lyn-cobol`, not in it: git would take them for a part of Lyn.

| | |
|---|---|
| `lyncb new my-app` | a page, sign-up, sign-in and a dashboard |
| `lyncb new my-app --saas` | the same with projects and settings, each account its own |
| `lyncb new my-app --minimal` | one page |
| `lyncb new my-app --api` | endpoints, no pages |

`serve` compiles the app and compiles it again when a file changes. A mistake is shown in the terminal and in the
browser, [on this computer only](security.md#in-development).

## The files

| | |
|---|---|
| `lyn.json` | name, `database`, `port`, folders, `auth.table` |
| `.env` | secrets and settings, see [Security](security.md) |
| `public/` | files served as they are |
| `ui/pages/Index.lyncb` | `/` |
| `ui/pages/Login.lyncb`, `Register.lyncb`, `Dashboard.lyncb` | `/login`, `/register`, `/dashboard`: [signing in](auth.md) |
| `ui/Account.lyncb` | the server programs that they call |
| `ui/pages/Layout.lyncb` | goes around every page, which stands at `{children}` |
| `ui/pages/NotFound.lyncb` | the 404 page |
| `ui/components/Tickets.lyncb` | a component and the server program that it calls |
| `ui/**/*.lyncb` | everything else that you add: `ui/pages/About.lyncb` is `/about` |
| `database/app.sqlite` | the database; `database/migrations/` |

Every folder and key is in [Project structure and lyn.json](project-structure.md).

## A page with data

`ui/pages/Product.lyncb`, a new file:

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
           IF WS-ROW = SPACES
               CALL "LYN-PAGE-NOT-FOUND"
           END-IF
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

`/products/none` is a 404 until the table has rows. `lyncb make:crud Product` makes a page that shows, adds and deletes
them, for who is signed in.

Values go into SQL through `?` and a JSON list, never by `STRING`.

## Next

- [Pages and addresses](pages.md), [Components](components.md), [Server functions](server-functions.md)
- [Database](database.md), [Signing in](auth.md), [Every command](cli.md), [Project structure](project-structure.md)
- Four whole apps are in the clone: `lyncb serve lyn-cobol/examples/kanban`
