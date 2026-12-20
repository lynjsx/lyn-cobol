# Commands

`[dir]` is the app's folder; without it, the current one.

| | |
|---|---|
| `lyncb new <dir>` | a new app; a folder that exists is left alone |
| `lyncb serve [dir] [--port N] [--host A]` | run it |
| `lyncb serve --reuse` | the same; when this app's server already has the port, say so and end with status 0 |
| `lyncb serve --debug` | run it for a debugger, see [Debug in VS Code](editors.md#debug-in-vs-code) |
| `lyncb check [dir]` | report mistakes |
| `lyncb build [dir]` | the same; what was compiled is in `.lyn-cache/` |
| `lyncb list [dir]` | pages, endpoints, functions a browser can call, admin views, schedule |
| `lyncb queue:work [dir] [--once]` | run jobs |
| `lyncb queue:stats [dir]` | how many jobs wait, run, are done or failed |
| `lyncb schedule:list [dir]` | programs with `@Scheduled` |
| `lyncb ui:list` | ready-made components |
| `lyncb ui:add <Name> [dir]` | copy one into the app |
| `lyncb service:keygen` | keys for signed requests between services |
| `lyncb split:plan [dir]` | programs with `@Service` |
| `lyncb lsp` | mistakes while typing, for editors |

## check

```text
src/pages/Index.lyncb:9: WS-NAEM isn't declared in the DATA DIVISION of Index. Did you mean WS-NAME? [UNDEFINED]
```

It ends with status 1 when something is wrong, so it can stop a build. It opens no database and runs no `@Init`.

## lyn.json

| | |
|---|---|
| `name` | the title of pages without one |
| `lang` | the language of the pages: `"en"` |
| `database` | a file, or `":memory:"` |
| `port` | for `serve` without `--port`; else 8080 |
| `auth.table`, `auth.id` | the accounts and their key column (`id`), see [Signing in](auth.md) |
| `sessionCookie` | the name of the cookie |

## .env

Settings and secrets, one `NAME=value` on a line. What is set in the environment wins.

| | |
|---|---|
| `LYN_ENV` | `production` or `development` (the default) |
| `APP_KEY` | signs sessions and addresses; 32 characters or more |
| `TRUSTED_PROXIES` | addresses of your own web servers in front |
| `LYN_JOBS` | `off`: this server runs no jobs and no schedule |
| `LYN_ADMIN_PASSWORD`, `LYN_ADMIN_USER` | an account for the [Admin Console](admin.md): 10 characters or more; `admin` when no name is set |
| `LYN_ADMIN_TOKEN` | lets a program into the [Admin Console](admin.md) |
| `MAIL_DRIVER`, `MAIL_FROM`, `SMTP_HOST`, `SMTP_PORT` | [Mail](mail.md) |
| `CACHE_DRIVER`, `REDIS_HOST`, `REDIS_PORT` | [Cache](cache.md) |
