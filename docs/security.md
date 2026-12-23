# Security

## Who may do what

Guards are annotations in a `*>` comment of their own, above the program. They work above pages, components, endpoints
and functions. One that is misspelled, in the wrong place or in another kind of comment is an error when compiling.

| | |
|---|---|
| `*> @Auth` | signed in |
| `*> @Auth("admin", "staff")` | with one of these roles |
| `*> @Permission("loans.approve")` | with this permission |
| `*> @RateLimit(10, 60)` | 10 times in 60 seconds from one address; an IPv6 visitor's network (/64) is one |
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

## In development

Studio, reloading, and the Admin Console without signing in answer only a browser on this computer, at `localhost`, a
name that ends in `.localhost`, or `127.0.0.1`. A tunnel or proxy on this computer connects from here for people
anywhere, so Lyn reads the headers that say for whom: `X-Forwarded-For`, `X-Real-IP`, `CF-Connecting-IP`,
`True-Client-IP`, `X-Client-IP`, `X-Cluster-Client-IP`, `Fly-Client-IP`, `Forwarded` and `X-Forwarded-Host`. One that
names another computer closes them, and so does any `Via`. What isn't an address counts as another computer: `unknown`,
`127.1`, a `Forwarded` that isn't `name=value` from end to end. `TRUSTED_PROXIES` changes nothing about that.

**Lyn can't detect what passes on no address**, and takes its visitors for you:

- **Raw TCP forwards:** `ssh -R`, `ngrok tcp`.
- **Proxies that aren't set to pass the address on**, such as nginx with only `proxy_pass`.

Never put one of these in front of a development server that others can reach. A proxy on this computer has to send:

```nginx
proxy_set_header Host $http_host;
proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
```

Apache sends `X-Forwarded-For` by itself, and needs `ProxyPreserveHost On`. With an HTTP tunnel such as ngrok or
cloudflared others see the app but none of these tools. To show them the Admin Console, set `LYN_ADMIN_PASSWORD`, and
`LYN_ADMIN_HOSTS` to the tunnel's name.

The console's quick sign-in is one click on an administrator's account, without a password. It is there while nothing
else says who may come in: no `LYN_ADMIN_PASSWORD` or its hash, no `LYN_ADMIN_TOKEN`, no `admin.ability` in `lyn.json`.
It needs the address `localhost`, a name that ends in `.localhost`, or `127.0.0.1`: a name of `LYN_ADMIN_HOSTS` may be a
tunnel's, so the page then says where the quick sign-in works. Its session, in the app too, works only on this
computer. It ends when one of these is set, or when the account's password or role changes.

**Errors:** the file, the line and the reason when the app doesn't compile or a program stops at a mistake (a
subscript outside its table), and what the database said when the Admin Console can't read it, are shown to a browser
on this computer, by the same rule, and always stand in the terminal of `lyncb serve`. Everybody else gets what
production gives: status 500 without details. The page says where you find the reason. Passwords and keys in such a
text are hidden, for you too, also in the terminal. What a program says with `LYN-RPC-THROW` is for its visitors, wherever they are.

## In production

```ini
LYN_ENV=production
APP_KEY=at-least-32-characters-from-openssl-rand-hex-32
TRUSTED_PROXIES=127.0.0.1
```

**`serve` runs in development when neither `LYN_ENV` nor `APP_ENV` is set,** or with [a name for
it](cli.md#env); every other name, a mistyped `prodution` too, is production. In production it doesn't start without
`APP_KEY`, and Studio and reloading are off. Keep `.env` out of git: the `.gitignore` of `lyncb new` does.

Put a web server in front for TLS and for slow or very many visitors: Lyn speaks HTTP/1.1 without TLS, and takes 256
connections at a time. Requests may have 1 MB, uploads 50 MB.

## Not included

- Mail goes to a relay on this computer or network: there is no TLS.
- `LYN-AUTH-LOGIN` trusts what it gets: check the password first.
- Permissions have no expiry.
