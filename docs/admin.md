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
computer**, without signing in.

`/_lyn/admin/api/export.csv?table=members` gives a table without password and token columns. Text that a spreadsheet
would run as a formula gets a `'` in front. `/_lyn/admin/api/rbac` gives roles and permissions as JSON.
