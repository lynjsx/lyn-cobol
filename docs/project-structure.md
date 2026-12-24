# Project structure and lyn.json

Every Lyn port (PHP, Go, Python, Ruby, COBOL and the rest) uses the same project layout and the same `lyn.json`
keys, so a Lyn app looks the same whatever language runs it. This page is the same in every port; only the
code-entry file and the namespace syntax change. lyn-cobol has no code-entry file: there is no `app/` folder and no
bootstrap. Server programs are `.lyncb` files beside the pages, and `@Init` programs do what a bootstrap does
elsewhere (tables, roles). A file names its namespace itself: `*> @Namespace("App.Pages")`.

## The layout

`lyncb new my-app` creates:

```
my-app/
├── lyn.json              the project's settings (below)
├── .env                  APP_ENV, APP_KEY (random), the app's name; never committed
├── .gitignore            .env, .lyn-cache/, storage/, build/, dist/, *.sqlite*
├── ui/
│   ├── pages/            pages: ui/pages/Index.lyncb is /, ui/pages/Layout.lyncb goes around them
│   └── components/       components the pages use
├── public/               static files (images, CSS, favicon), served as they are
└── database/
    ├── app.sqlite        the SQLite database (made at the first start, gitignored)
    └── migrations/       migrations: .sql files, run in file-name order
```

While it runs, the app adds `storage/` (the files programs write with `LYN-STORAGE-PUT`) and `.lyn-cache/` (what
was compiled, the `file` cache in `.lyn-cache/data`, and `.lyn-cache/mail.log` with `MAIL_DRIVER=log`). Both are
gitignored.

Other folders under `ui/` are yours: `ui/api/` for endpoints, `ui/billing/` for a team's feature. Every source
file under a source folder belongs to the project.

## File extensions

A source file ends in `.lyncb` or in `.lcob`: `Card.lyncb` and `Card.lcob` are the same kind of file. Use the one you
like, or both in one project; components, pages, layouts and hot reloading work across them. To switch, rename the
files: nothing in them changes, and addresses stay the same (`ui/pages/About.lcob` is still `/about`).

`"extension"` in lyn.json says which one the generators write (`lyncb ui:add`, Studio's UI kit and its CRUD
generator). `lyncb new my-app --ext=lcob` starts an app with it. A program can't be in two files, so having both
`Card.lyncb` and `Card.lcob` declare `Card` is an error that names both files; the generators replace or refuse the
file that is there, whichever extension it has.

Every Lyn port has two extensions: its own `.lyn…` one, and `l` with the language's (`.lpy`, `.lrs`, `.lgo`).

## lyn.json

```json
{
    "name": "My App",
    "sources": ["ui"],
    "pages": "ui/pages",
    "components": "ui/components",
    "extension": "lyncb",
    "public": "public",
    "cache": ".lyn-cache",
    "navigation": "mpa",
    "database": "database/app.sqlite",
    "migrations": "database/migrations",
    "auth": { "table": "users" },
    "port": 8080
}
```

Every key may be left out; the default is used then. `lyncb new` writes them all so they are easy to find and
change. Paths are relative to the folder lyn.json is in (absolute paths work too).

| Key | Meaning | Default |
| --- | --- | --- |
| `name` | The app's name: the title of pages without one, and the Admin Console's title (`<name> Admin`) | none (pages: `Lyn COBOL App`, the console: `Lyn Admin`) |
| `sources` | The source folders. A list: a COBOL file names its namespace with `*> @Namespace`, not by its folder. `{"ui": "App.Ui"}` is read too; only its folders count | `["ui"]` |
| `pages` | The pages folder; `false` for none (`@Endpoint` programs still work) | `pages` (or `Pages`) in the first source folder |
| `components` | The components folder: where `lyncb ui:add` and Studio's UI kit put components | `components` (or `Components`) in the first source folder |
| `extension` | What the generators name source files: `"lyncb"` or `"lcob"`. Files of both are always read | `"lyncb"` |
| `public` | Static files, served as they are (never dotfiles) | `public` |
| `cache` | Compiled files and the cache's data: a folder of its own. In another one than `.lyn-cache` a build deletes only its own old libraries | `.lyn-cache` |
| `navigation` | `"spa"`: links load the next page in the background and keep shared layouts alive; `"mpa"`: every link loads a whole page | `"mpa"` |
| `database` | The SQLite database, or `":memory:"`. The file and its folder are made at the first start | none: in memory |
| `migrations` | The migrations folder: `lyncb migrate` and Studio's Migrations tab run its `.sql` files, and Studio's CRUD generator writes there | `database/migrations` |
| `port` | The port `lyncb serve` listens on unless `--port` is given | `8080` |

A key whose value is of the wrong kind (`"pages": 7`, `"navigation": "fast"`) is as if it weren't there: the server
says so once, by name (`lyn.json: "pages" is a folder path, or false for none (the default is used)`), Studio's
Diagnostics list it, and the rest of the file counts. `lyncb check` lists it as a problem of `lyn.json` and fails,
so a build stops. A `"port"` that isn't one stops `lyncb serve`.

lyn-cobol: `"ssr"` is accepted as another name for `"mpa"`. Links always load a whole page: `"spa"` is read and
Studio shows it, but it changes nothing yet. A migration's part after a line `-- down` undoes it.

Keys only lyn-cobol reads:

| Key | Meaning |
| --- | --- |
| `lang` | the language of the pages: `"en"` |
| `auth.table`, `auth.id` | the accounts and their key column (`id`), see [Signing in](auth.md) |
| `sessionCookie` | the name of the session cookie (`lyn_session`) |
| `admin` | `title`, `ability` and `groups` of the [Admin Console](admin.md) |

## Folder names and case

The standard folders are lowercase: `ui/pages`, `ui/components`. A port may keep another case only where its
language has a hard rule that requires it.

**lyn-cobol has no such rule.** The folder doesn't make the namespace: `ui/pages/Index.lyncb` starts with
`*> @Namespace("App.Pages")` because it says so, and `ui/components/Tickets.lyncb` with
`*> @Namespace("App.Components")`. A page uses the components with `*> @Use("App.Components")`. Page and component
files keep their program's name (`Index.lyncb`, `Tickets.lyncb`); the address of a page comes from its file name in
`ui/pages`.

## Compatibility

Projects made before this layout keep working unchanged:

- lyn-cobol: a `src/` folder is read when there is no `ui/` and `sources` isn't set, and the server prints one line:
  `src/ is now ui/: rename the folder (git mv src ui), or keep it with "sources": ["src"] in lyn.json`.
  `src/Pages` and `src/Components` are found too.
- lyn-cobol: a project with a `data/` folder, or with its database in `data/`, keeps `data/storage`, `data/cache`
  and `data/mail.log`, and the server prints one line: `data/ is now database/ (the database), storage/ (files the
  app writes) and .lyn-cache/ (file cache, mail.log): move them; data/ is used while it is there`.
- Other ports read their old keys and folders too (for example Lua's `sourceDir`, Java's and OCaml's `title`) and
  print one line naming the new key or folder.

`lyncb new` only writes the standard layout.

## What `lyncb new` writes

`lyn.json` with every key above, `.env` with a random `APP_KEY` that only you can read, `.gitignore`,
`database/migrations/`, `public/style.css`, `ui/pages/Index.lyncb`, `Layout.lyncb` and `NotFound.lyncb`. And with

- no option: `ui/components/Tickets.lyncb`, and the sign-in: `ui/Account.lyncb`, `ui/pages/Login.lyncb`, `Register.lyncb`, `Dashboard.lyncb` and
  the migration of the table `users`
- `--saas`: the sign-in, `ui/pages/Projects.lyncb` and `Settings.lyncb`, and the migration of `projects`
- `--minimal`: nothing more, and no `"auth"` in `lyn.json`
- `--api`: `ui/api/Ping.lyncb` in place of the pages, and no `"auth"`

`--preset=saas` is the same as `--saas`. The folder has to be empty, but for what a new repository has:
`.git`, `README.md`, `LICENSE` and a `.gitignore`, which gets the lines that it lacks.

The app's name comes from its folder: `lyncb new my-shop` names it "My Shop" in `lyn.json` and `.env`.

## Upgrading an existing project

Nothing has to change. To use the standard layout:

1. `git mv src ui`, and change `"sources"`, `"pages"` or `"components"` in lyn.json if they name `src`. Namespaces
   stay as they are.
2. Move the database: `mkdir database && mv data/app.sqlite database/app.sqlite` (or the file `"database"` names),
   and set `"database": "database/app.sqlite"`.
3. Move `data/storage` to `storage/`, and delete `data/` (the file cache and `mail.log` start anew in
   `.lyn-cache/`). The notices go away.
4. Add the keys you want: `components`, `migrations`, `port`.
