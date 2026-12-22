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

## This computer

Studio, the Admin Console when nothing guards it, and the console's quick sign-in (one click on an administrator in
development) are for the developer at this computer. A request is from this computer only when:

- the address that connected is a loopback address (`127.0.0.0/8`, `::1`), never the one `TRUSTED_PROXIES` takes from
  a header;
- every address in `X-Forwarded-For`, `X-Real-IP`, `CF-Connecting-IP`, `True-Client-IP`, `X-Client-IP`,
  `X-Cluster-Client-IP`, `Fly-Client-IP` and the `for=` of `Forwarded` is a loopback address too. Other spellings
  (`X_Forwarded_For`, `x.real.ip`), a header sent twice, `unknown`, a hidden or a malformed address count as another
  computer;
- `X-Forwarded-Host`, when it is sent, is `localhost`, a `*.localhost` name, a loopback address or the Host itself.

The quick sign-in also needs the Host to be `localhost`, a `*.localhost` name or a loopback address: a name of
`LYN_ADMIN_HOSTS` doesn't do: the sign-in page then says to open it at `localhost`. Its session works from this
computer only, and ends when a password, a token or an ability is set, or when the account's password or role changes. A tunnel (ngrok, cloudflared) connects from `127.0.0.1` for anyone, but names the visitor in one of
these headers, so it gets 403.

What passes on no header can't be told from a browser here: a raw TCP forward (`ssh -R`, `ngrok tcp`, `socat`), and
a proxy on this computer that doesn't add `X-Forwarded-For`. Set `LYN_ADMIN_PASSWORD` before you share a development
server that way. A proxy on this computer must keep the Host and add the visitor's address: nginx with
`proxy_set_header Host $host;` and `proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;` (as in
[Deploying](deploying.md#4-a-web-server-in-front)), Apache with `ProxyPreserveHost On` (it adds `X-Forwarded-For`
itself).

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
