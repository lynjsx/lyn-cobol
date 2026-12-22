# Admin Console

`/_lyn/admin` lists the programs with `*> @Admin` and shows what they answer.

```cobol
*> @Admin(label="Members", renderer="table", group="People")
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

| `renderer` | shows |
|---|---|
| `table`, `cards`, `timeline` | a list of rows |
| `stats`, `kv`, `chart` | `{"members": 7}` or `[{"label": "Members", "value": 7}]` |
| `json`, `markdown` | the answer as plain text |
| `html` | HTML in a frame without scripts |

## Who gets in

Accounts with the role `admin` or `superadmin` or the permission `admin.access`, and requests with the header
`X-Lyn-Admin-Token` when `LYN_ADMIN_TOKEN` has 32 characters or more. **In development also every browser on this
computer**, without signing in. Visitors who come [through a tunnel or proxy](security.md#in-development) have to sign in.

An account for the console alone, also for an app without users:

```bash
LYN_ADMIN_USER=boss LYN_ADMIN_PASSWORD='at least ten characters' LYN_ENV=production lyncb serve
```

`/_lyn/admin` then asks for the name and the password. Ten tries a minute; another password ends the sessions of the old one.

`/_lyn/admin/api/export.csv?table=members` gives a table without password and token columns. Text that a spreadsheet
would run as a formula gets a `'` in front. `/_lyn/admin/api/rbac` gives roles and permissions as JSON.

## Figures and charts

```cobol
*> @Admin(label="Today", renderer="stats", group="Shop")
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

*> @Admin(label="Stock", renderer="chart", group="Shop")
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

`@Admin` programs get no values and show no form: they only look. Put changes on a [page](pages.md) with `@Auth("admin")`.
