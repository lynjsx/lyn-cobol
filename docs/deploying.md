# Running it for visitors

The server needs GnuCOBOL, a C compiler, SQLite and `lyncb`: the app is compiled there at every start.

## 1. Settings

```ini
# .env, readable only for the account that runs the app
LYN_ENV=production
APP_KEY=the-64-characters-of-openssl-rand-hex-32
TRUSTED_PROXIES=127.0.0.1
```

**Without `LYN_ENV` it runs in development**, with Studio, and the Admin Console open to this computer. Behind
a web server that doesn't send `X-Forwarded-For` that means [to everybody](security.md#in-development).

In production the Admin Console asks for a sign-in: set `LYN_ADMIN_PASSWORD_HASH`, or give the app a users table
with administrators, see [Who gets in](admin.md#who-gets-in). With nothing set it answers 403.

## 2. Look first

```bash
lyncb check /srv/shop
```

An app with a mistake doesn't start.

## 3. Keep it running

```ini
# /etc/systemd/system/shop.service
[Unit]
After=network.target

[Service]
User=shop
WorkingDirectory=/srv/shop
ExecStart=/usr/local/bin/lyncb serve /srv/shop --port 8080
Restart=always

[Install]
WantedBy=multi-user.target
```

The account must be able to write to `/srv/shop/database`, `/srv/shop/storage` and `/srv/shop/.lyn-cache`.

When COBOL goes wrong in a way that ends the program, only a worker ends:

- After a page or a function that did it, the next worker starts at once, however often that happens. Visitors who
  arrive in between wait a moment; those whose request the ended worker had taken already get 503 with `Retry-After`.
- After a job or a scheduled program that did it, the next worker answers visitors at once too, but runs jobs and
  scheduled programs only after 1 second, then 2, 4 and so on, up to 30.
- A worker that ends before it can answer anybody (`@Init` goes wrong, say) is followed by another one after 1 second,
  2, 4 and so on, up to 30. Visitors meanwhile get 503 with `Retry-After`. In development a changed file ends the wait.

The terminal says each time which of them it was. The first worker is different: when that one can't start, the server
ends.

## 4. A web server in front

Lyn speaks HTTP/1.1 without TLS. With Caddy:

```text
shop.example.com {
    reverse_proxy 127.0.0.1:8080
}
```

With nginx:

```nginx
location / {
    proxy_pass http://127.0.0.1:8080;
    proxy_set_header Host $host;
    proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
    proxy_set_header X-Forwarded-Proto $scheme;
}
```

`TRUSTED_PROXIES` has the address of that server; with several in front, all of them, separated by commas. Without it
every visitor seems to come from there, and `@RateLimit` counts them together.

## 5. A new version

```bash
cd /srv/shop && git pull && lyncb check . && sudo systemctl restart shop
```

In production changed files don't restart the app.

## Copies

The database is one file. Copy it with SQLite, which is safe while the app runs:

```bash
sqlite3 /srv/shop/database/app.sqlite ".backup /srv/backup/shop.sqlite"
```

Copy `storage/` too.

To go back to a copy, put it beside the database and rename it: the running app sees the new file at its next request.
Don't copy it over the old one, which can leave the app with half of each:

```bash
cp /srv/backup/shop.sqlite /srv/shop/database/new.sqlite
mv /srv/shop/database/new.sqlite /srv/shop/database/app.sqlite
```

## Is it up?

`/_lyn/health` answers `{"ok":true}`.
