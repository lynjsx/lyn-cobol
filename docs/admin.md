# Admin Console

`/_lyn/admin` is for the people who run the app. It lists programs and endpoints and shows what they answer: tables,
figures, charts, forms, CSV imports. Its pages are the same in every Lyn port.

```cobol
*> @Admin(title="Members", type="table", group="People")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. ADMIN-MEMBERS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ROWS            PIC X(8000) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-DB-QUERY" USING "SELECT id, name FROM users" "[]" WS-ROWS
           CALL "LYN-RPC-RETURN-JSON" USING WS-ROWS
           GOBACK.
       END PROGRAM ADMIN-MEMBERS.
```

Its tabs: **Overview**, one tab for each group (`group="People"`), **Access Control**, and **Docs**, which explains
every key and type with examples in COBOL.

## What it lists

- programs with `*> @Admin(...)` above them. One that no browser code calls runs only here, never through `/_lyn/rpc`.
- endpoints with `*> @Admin`, and endpoints at `/admin/...` or `/api/admin/...`
- functions that browser code calls, named `ADMIN-...` or guarded with `*> @Auth("admin")`

When the console runs a program, the program's own `@Auth`, `@Permission` and `@RateLimit` still apply.

```cobol
*> @Endpoint(GET, "/api/admin/low-stock")
*> @Auth("admin")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. LOW-STOCK.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ROWS            PIC X(8000) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-DB-QUERY" USING "SELECT sku, name, stock FROM teas WHERE stock < 5 ORDER BY stock" "[]" WS-ROWS
           CALL "LYN-RES-JSON" USING WS-ROWS
           GOBACK.
       END PROGRAM LOW-STOCK.
```

This one needs no `@Admin`: its address puts it in the tab "Low Stock", as a table. The console calls an endpoint at
its own address, like a browser.

## @Admin

`key="value"`, all on the annotation's line:

| | |
|---|---|
| `title` | the card's title; else the PROGRAM-ID made readable |
| `type` | what it shows, see below; else guessed from the PROGRAM-ID and the method |
| `group` | the tab; else for an endpoint the part of its address after `/api/admin/`, else `General` |
| `description`, `icon` | a line under the title; an icon's name: `users`, `shield`, `chart` ... |
| `order`, `groupOrder` | whole numbers, without quotes: the place in the tab (100), the place of the tab |
| `confirm`, `danger` | a question before it runs; `"true"` makes the button red |
| `submitLabel` | the button's text |
| `columns` | `"sku,name,stock"`: a table's first columns, the header of an import's template |
| `autoLoad` | `"true"` or `"false"`: whether it runs when the tab opens |
| `label`, `renderer` | the old names of `title` and `type` |

A key or type that doesn't exist stops `lyncb check`.

| `type` | shows | the program answers |
|---|---|---|
| `table`, `log` | rows to search and sort, and export as CSV | a list of rows, or `{"items": [...]}` |
| `stats` | figures | `{"teas": 7, "packs": 40}` |
| `chart` | bars | `[{"label": "Sencha", "value": 12}]` |
| `detail` | names and values | an object |
| `form`, `action` | a form, or a button | anything |
| `import` | a CSV file to drop or paste, with a preview | `{"imported": 3, "skipped": 0, "errors": []}` |
| `custom` | rows, an object or the JSON | anything |

`table`, `log`, `stats`, `chart` and `detail` run when the tab opens, unless the program has `@Params`. Of the old
`renderer` values, `cards` is a table, `timeline` a log, `kv` a detail, and `json`, `markdown` and `html` custom.

## Figures and charts

```cobol
*> @Admin(title="Today", type="stats", group="Shop")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. ADMIN-TODAY.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ROW             PIC X(400) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-DB-ONE" USING "SELECT COUNT(*) AS teas, SUM(stock) AS packs FROM teas" "[]" WS-ROW
           CALL "LYN-RPC-RETURN-JSON" USING WS-ROW
           GOBACK.
       END PROGRAM ADMIN-TODAY.

*> @Admin(title="Stock", type="chart", group="Shop")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. ADMIN-STOCK.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ROWS            PIC X(8000) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-DB-QUERY" USING "SELECT name AS label, stock AS value FROM teas ORDER BY stock DESC LIMIT 10" "[]" WS-ROWS
           CALL "LYN-RPC-RETURN-JSON" USING WS-ROWS
           GOBACK.
       END PROGRAM ADMIN-STOCK.
```

## Forms

`@Params` makes the form: a field for each value, in order. The program reads them as a server function does, and
`LYN-RPC-THROW` shows its message in red:

```cobol
*> @Admin(title="Restock", type="form", group="Shop", submitLabel="Add packs")
*> @Params(sku: string, packs: int)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. ADMIN-RESTOCK.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-PACKS           BINARY-LONG VALUE 0.
       01 WS-PACKS-D         BINARY-DOUBLE VALUE 0.
       01 WS-ARGS            PIC X(100) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-SKU
           CALL "LYN-RPC-ARG-INT" USING 2 WS-PACKS
           IF WS-PACKS < 1 OR WS-PACKS > 500
               CALL "LYN-RPC-THROW" USING "1 to 500 packs"
               GOBACK
           END-IF
           MOVE WS-PACKS TO WS-PACKS-D
           CALL "LYN-JSON-ADD-INT" USING WS-ARGS WS-PACKS-D
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-SKU
           CALL "LYN-DB-EXEC" USING "UPDATE teas SET stock = stock + ? WHERE sku = ?" WS-ARGS
           IF RETURN-CODE NOT = 1
               CALL "LYN-RPC-THROW" USING "There is no such tea"
               GOBACK
           END-IF
           CALL "LYN-RPC-RETURN-JSON" USING '{"ok":true}'
           GOBACK.
       END PROGRAM ADMIN-RESTOCK.
```

A field's kind comes from its type and name: `bool` is a checkbox, `int` and `float` a number, `array` JSON, and a
name with `password`, `email`, `date` or `url` in it gets that kind of field. After a form or an action, the tab's
tables and figures load again.

An import gets the rows of the CSV as a JSON list: `*> @Params(rows: array)`, read with `LYN-RPC-ARG-STR`. The
browser reads the file; no upload reaches the server. The Docs tab has a whole import program.

## Who gets in

| | |
|---|---|
| development, nothing set | this computer, without signing in |
| a users table | a sign-in, for administrators only: the role `admin`, `super`, `superadmin`, `super_admin` or `owner`. In development, with nothing else set, the sign-in page also lists them, for a sign-in with one click on this computer |
| `LYN_ADMIN_PASSWORD_HASH` or `LYN_ADMIN_PASSWORD` | a sign-in with this one account, named by `LYN_ADMIN_USER` or `LYN_ADMIN_EMAIL` (else `admin`) |
| `"admin": {"ability": "admin.access"}` in lyn.json | a signed-in account with this permission or role |
| `LYN_ADMIN_TOKEN` | scripts that send it in the header `X-Lyn-Admin-Token` |

In production with none of them, `/_lyn/admin` answers 403.

The users table is lyn.json's `auth.table`, else a table named `users` (a view will do), with an `email` or `username`
column and a column whose name starts with `password`, made with `LYN-AUTH-HASH`. Signing in to the console with it
signs in to the app too, so `@Auth` programs run. The `.env` account isn't one of the app's: programs with `@Auth` or
`@Permission` answer 401 to it. When both are there, only the `.env` account signs in.

A password of its own for the console, kept as a hash ([`lyncb admin:hash`](cli.md#adminhash) prints the line):

```ini
# .env
LYN_ENV=production
LYN_ADMIN_USER=boss
LYN_ADMIN_PASSWORD_HASH='$lyn-pbkdf2-sha256$600000$...'
LYN_ADMIN_HOSTS=admin.example.com
```

`LYN_ADMIN_PASSWORD` takes the password itself, 10 characters or more. `LYN_ADMIN_TOKEN` has 32 characters or more:

```bash
curl -H 'X-Lyn-Admin: 1' -H "X-Lyn-Admin-Token: $LYN_ADMIN_TOKEN" https://admin.example.com/_lyn/admin/api/schema
curl -H 'X-Lyn-Admin: 1' -H "X-Lyn-Admin-Token: $LYN_ADMIN_TOKEN" 'https://admin.example.com/_lyn/admin/api/export.csv?table=members'
```

`api/export.csv` gives up to 5,000 rows of a table, without the columns of passwords, tokens and other secrets; a cell
a spreadsheet would read as a formula (`=`, `+`, `-`, `@`) starts with `'`.

- Ten tries to sign in a minute from one address, and 20 in five minutes at one account from addresses that haven't
  signed in to it in the last 30 days. Then 429.
- A session ends when the password changes, or when the account is deleted or is no administrator any more.
- In development the console only answers to `localhost`, `*.localhost` and IP addresses, also when a password is set.
  `LYN_ADMIN_HOSTS` adds names, separated by commas. With an ability, for a script with the token, and in production,
  `LYN_ADMIN_HOSTS`, when it is set, is the list, and otherwise any name will do.
- While the database can't be read, nobody gets in by an account of the app, also not at this computer in development:
  the page (403) and its calls (503) say that Lyn can't tell who may come in. `LYN_ADMIN_PASSWORD` and the token still
  work; what needs the database then answers 503. The reason stands in the terminal of `lyncb serve` and in Studio.
- Without a password, a token or an ability, it also answers only to this computer, not through a tunnel, and the
  quick sign-in works only at `localhost`: see [In development](security.md#in-development).
- Every call of the page carries `X-Lyn-Admin: 1` and is refused from other sites. No answer of the console may be
  put in a frame or kept in a cache.
- A call sends a JSON object, or nothing: broken JSON, a list or a text is `400 Send a JSON object`.

## lyn.json

```json
{
    "name": "Tea shop",
    "admin": {
        "title": "Tea shop Admin",
        "groups": { "Shop": { "icon": "dashboard", "order": 1, "description": "Teas and stock" } }
    }
}
```

The title is `<name> Admin` when there is none. A group's `order` places its tab; without it, `groupOrder` does.

## Access Control

Roles, permissions and user groups, with names people read, kept in the same tables as `LYN-PERM-DEFINE-ROLE` and
`LYN-PERM-GRANT-ROLE`: a change counts for `@Permission` at once. The permissions the code names (`@Permission("...")`,
`permission="..."` on a tag) are listed with the file they are in. **Inspect** shows one user's roles, groups and
permissions, and whether one key is allowed.

Changes need a database. Access Control is for administrators and accounts with the permission `admin.rbac`; such an
account may only hand out the permissions it has, and none that is denied to it. A change is made whole or not at all,
and not at all when something it is checked with can't be read.
