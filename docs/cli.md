# Commands

`[dir]` is the app's folder; without it, the current one. A folder inside the app is good, too: the nearest `lyn.json` above it counts.
Without one, a command says so and makes nothing. An option that a command doesn't know is an error.

| | |
|---|---|
| `lyncb new <dir> [--minimal\|--api\|--saas] [--ext=lcob]` | a new app in the [standard layout](project-structure.md), in a folder that is new or empty (a repository's `.git`, `.gitignore`, `README.md`, `LICENSE` may be there); it says what to type next. Without an option it has a sign-in, see [Getting started](getting-started.md#the-first-app). `--ext=lcob`: its files end in [`.lcob`](project-structure.md#file-extensions) |
| `lyncb serve [dir] [--port N] [--host A]` | run it (`lyncb dev` is the same) |
| `lyncb check [dir]` | report mistakes |
| `lyncb build [dir]` | the same; what was compiled is in `.lyn-cache/` |
| `lyncb list [dir] [--json]` | pages, endpoints, functions a browser can call, admin views, schedule |
| `lyncb migrate [dir]` | run the new files of `database/migrations`, see [below](#migrate) |
| `lyncb migrate:rollback [dir]` | undo what the last one did (`lyncb migrate --rollback` is the same) |
| `lyncb migrate:status [dir]` | which have run (`lyncb migrate --status` is the same) |
| `lyncb make:page <name> [dir]` | a new page: `about`, `shop/price-list`, `teas/[id]` |
| `lyncb make:component <Name> [dir]` | a new component |
| `lyncb make:migration <name> [dir]` | a new migration; `create_notes` makes the table `notes` |
| `lyncb make:crud <Model> [field:type ...] [dir]` | a page for a table, see [below](#makecrud) |
| `lyncb queue:work [dir] [--once]` | run jobs |
| `lyncb queue:stats [dir]` | how many jobs wait, run, are done or failed |
| `lyncb queue:failed [dir]` | the jobs that failed for good, and why |
| `lyncb schedule:list [dir]` | programs with `@Scheduled` |
| `lyncb schedule:run [dir]` | run those that are due in this minute, once: for the system's cron, with `LYN_JOBS=off` for the server |
| `lyncb ui:list` | ready-made components |
| `lyncb ui:add <Name> [dir]`, `lyncb ui:add --all [dir]` | copy one, or all, into the app, unless it is there already (as `.lyncb` or `.lcob`) |
| `lyncb service:keygen` | keys for signed requests between services |
| `lyncb admin:hash` | reads a password, prints `LYN_ADMIN_PASSWORD_HASH` for `.env` |
| `lyncb split:plan [dir]` | programs with `@Service` |
| `lyncb clear [dir]` | delete `.lyn-cache`, not a folder that `"cache"` in lyn.json names elsewhere |
| `lyncb lsp` | mistakes while typing, for editors |
| `lyncb version`, `lyncb help` | its version, and this list |

## make:crud

```bash
lyncb make:crud Product name:string price:float      # or --fields=name:string,price:float
lyncb migrate
```

It writes `ui/pages/Products.lyncb`, which shows the rows, adds and deletes some, and a migration when there is no such table
yet. For a table that is there it takes the table's columns. Types: `string`, `text`, `int`, `float`, `bool`, `date`,
`datetime`. `--virtual` makes one long list in place of pages, `--force` replaces the file.

Who is signed in may open the page and call its programs. `--public` opens both to everybody. The page of the accounts (`users`, or
`auth.table`) is for the role `admin` unless you say `--public`. Studio's SQL runner gives the role while you develop:
`UPDATE users SET role = 'admin' WHERE email = 'you@example.com'`.

## check

```text
ui/pages/Index.lyncb:9: WS-NAEM isn't declared in the DATA DIVISION of Index. Did you mean WS-NAME? [UNDEFINED]
```

It ends with status 1 when something is wrong (a key of the wrong type in lyn.json too: `lyn.json:1: "pages" is a
folder path, or false for none [CONFIG]`), so it can stop a build. It opens no database and runs no `@Init`.

## admin:hash

The [Admin Console](admin.md)'s own account, with a hash in `.env` instead of the password:

```bash
lyncb admin:hash
Password (10 characters or more), then Enter:
LYN_ADMIN_PASSWORD_HASH='$lyn-pbkdf2-sha256$600000$...'
```

It reads the first line of its input, so the password stays out of the shell's history. `lyncb admin:hash < file`
works too. A password under 10 characters ends with status 1.

## migrate

```bash
lyncb migrate              # run the files of database/migrations that haven't run, in one transaction
lyncb migrate:status       # which ran, which wait
lyncb migrate:rollback     # undo the last run, with each file's part after "-- down"
```

When one file fails, nothing of the run stays, and it ends with status 1. Two at the same time don't run a file twice.

`lyncb make:migration add_origin` makes a new file. Its name begins with the time in UTC and is always later than those that
are there, so they run in the order in which they were made. `serve` runs none: it says when some wait.

## lyn.json

| | |
|---|---|
| `name` | the title of pages without one |
| `lang` | the language of the pages: `"en"` |
| `database` | a file, or `":memory:"`; `lyncb new` writes `database/app.sqlite` |
| `port` | for `serve` without `--port`; else 8080 |
| `extension` | what new source files end in: `"lyncb"` (the default) or `"lcob"`, see [File extensions](project-structure.md#file-extensions) |
| `sources`, `pages`, `components`, `public`, `cache`, `migrations`, `navigation` | the folders, see [Project structure](project-structure.md) |
| `auth.table`, `auth.id` | the accounts and their key column (`id`), see [Signing in](auth.md) |
| `sessionCookie` | the name of the cookie |
| `admin` | `title`, `ability` and `groups` of the [Admin Console](admin.md) |

## .env

Settings and secrets, one `NAME=value` on a line. A value may stand in quotes, and a comment behind it: ` # ...`. What is
set in the environment wins. An `.env` or `lyn.json` that is there but can't be read, or isn't text, stops the start.

| | |
|---|---|
| `LYN_ENV` | `production` (or `prod`), or `development` (or `dev`, `local`, `test`, `testing`), which is also the default when nothing is set. Any other name counts as production, and the terminal says so. `APP_ENV` when it is empty or not set |
| `APP_KEY` | signs sessions and addresses; 32 characters or more |
| `TRUSTED_PROXIES` | addresses of your own web servers in front, separated by commas |
| `LYN_JOBS` | `off`: this server runs no jobs and no schedule |
| `LYN_ADMIN_PASSWORD_HASH`, `LYN_ADMIN_PASSWORD` | the [Admin Console](admin.md)'s own account: a hash from `lyncb admin:hash`, or the password, 10 characters or more |
| `LYN_ADMIN_USER`, `LYN_ADMIN_EMAIL` | its name; `admin` when none is set |
| `LYN_ADMIN_TOKEN` | lets a program into the [Admin Console](admin.md): 32 characters or more |
| `LYN_ADMIN_HOSTS`, `LYN_STUDIO_HOSTS` | more host names, separated by commas, for the console and Studio |
| `MAIL_DRIVER`, `MAIL_FROM`, `SMTP_HOST`, `SMTP_PORT` | [Mail](mail.md) |
| `CACHE_DRIVER`, `REDIS_HOST`, `REDIS_PORT` | [Cache](cache.md) |
