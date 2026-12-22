# Security

## Who may do what

Guards are annotations in a `*>` comment of their own, above the program. They work above pages, components, endpoints
and functions. One that is misspelled, in the wrong place or in another kind of comment is an error when compiling.

| | |
|---|---|
| `*> @Auth` | signed in |
| `*> @Auth("admin", "staff")` | with one of these roles |
| `*> @Permission("loans.approve")` | with this permission |
| `*> @RateLimit(10, 60)` | 10 times in 60 seconds from one address |
| `*> @Public` | everybody |

```cobol
*> @Permission("loans.approve")
*> @Params(id: int)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. approveLoan.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ID              BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-INT" USING 1 WS-ID
           CALL "LYN-RPC-RETURN-TEXT" USING "Approved"
           GOBACK.
       END PROGRAM approveLoan.

*> @Init
       IDENTIFICATION DIVISION.
       PROGRAM-ID. ROLES.

       PROCEDURE DIVISION.
           CALL "LYN-PERM-DEFINE-ROLE" USING "board" "The board"
           CALL "LYN-PERM-GRANT-ROLE" USING "board" "loans.approve"
           CALL "LYN-PERM-ASSIGN" USING "1" "board"
           GOBACK.
       END PROGRAM ROLES.
```

- A browser can only call functions that browser code calls. Every other name gets the same 404.
- A guard is asked when the request comes from a browser, not when one COBOL program calls another.
- `<button permission="loans.approve">` leaves the button out of the page. It guards nothing: the function needs its own.
- A function must still check whether this person may touch this row.

## Signing in

`LYN-AUTH-LOGIN` takes the account as JSON with an `id`. Name the table in `lyn.json`:

```json
{ "name": "Shop", "database": "database/app.sqlite", "auth": { "table": "users" } }
```

Then every request looks the account up again: a deleted account is signed out, a changed role counts at once, and a
changed password ends the old sessions. Without `auth.table` none of that happens. Sessions are in the database and
end after 12 hours without a visit, or after 7 days.

Use `LYN-AUTH-HASH` and `LYN-AUTH-VERIFY` for passwords (600,000 rounds of PBKDF2), and `LYN-AUTH-DUMMY-VERIFY` when the
account doesn't exist, so that both take as long.

## In production

```ini
LYN_ENV=production
APP_KEY=at-least-32-characters-from-openssl-rand-hex-32
TRUSTED_PROXIES=127.0.0.1
```

**`serve` runs in development unless `LYN_ENV` (or `APP_ENV`) is `production`.** In production it doesn't start without
`APP_KEY`, and Studio and reloading are off. Keep `.env` out of git: the `.gitignore` of `lyncb new` does.

Put a web server in front for TLS and for slow or very many visitors: Lyn speaks HTTP/1.1 without TLS, and takes 256
connections at a time. Requests may have 1 MB, uploads 50 MB.

## Not included

- Mail goes to a relay on this computer or network: there is no TLS.
- `LYN-AUTH-LOGIN` trusts what it gets: check the password first.
- Permissions have no expiry.
