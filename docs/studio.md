# Studio

`/_lyn/studio` shows what is in the app while you work on it, and lets you try its parts. Its page is the same in
every Lyn port; `lyncb serve` prints its address.

| Tab | |
|---|---|
| **Overview** | how many pages, endpoints, components, functions and tables; the last compile; the cache's keys, with Forget and Flush; `.env` |
| **Routes & RPC** | pages, endpoints and functions with their annotations; call a function with JSON values |
| **Components** | the component graph, below |
| **Auth & Middleware** | be another account of the users table for a while; which addresses are guarded, and by what |
| **Database** | tables and their rows, SQL, migrations, the queue |
| **UI & Generator** | the UI kit, components from GitHub, a CRUD page for a table, bundles to export and install |
| **Profiler** | the last 100 requests, with their values, headers, answer and SQL |
| **Diagnostics** | what `lyncb check` finds, without running cobc |

It is for development, for a browser on this computer that asks for `localhost`, `*.localhost` or an IP address
(`LYN_STUDIO_HOSTS` adds names, separated by commas). It answers 404 in production, and 403 through a tunnel or a
proxy that names another computer, and to requests from other sites: see [This computer](security.md#this-computer). What changes something needs `POST` and the header `X-Lyn-Studio: 1`, which only Studio's
page sends.

## What the tabs do

- **.env**: a value whose name has `SECRET`, `PASS`, `TOKEN`, `KEY`, `PRIVATE`, `CREDENTIAL`, `AUTH` or `DSN` in it
  shows only its ends (`sk_l••••••••3f9a`; under 8 characters, nothing). **Unmask** asks for the whole value.
- **RPC**: the call goes to `/_lyn/rpc`, as from a page, so only functions that browser code calls answer.
- **Impersonation**: up to 50 accounts of the users table (`auth.table`, else `users`). Picking one signs you in as
  it; **Stop impersonating** signs you in as you were.
- **Rows**: 25 a page, without the columns of passwords, tokens and other secrets. `lyn_sessions` isn't shown.
  For scripts, `/_lyn/studio/api/db?table=users` still gives the tables and the first 100 rows of one, the same way.
- **SQL**: one statement that only reads runs read-only, and shows its first 200 rows. Anything else runs only with
  **Allow write queries** ticked.
- **Profiler**: what is secret shows as `••••••••`: values under names such as `password`, `token`, `api_key`,
  `secret`, `ssn` or `pin`; the arguments of a function whose `@Params` name is one of those (the browser sends them
  by position), and every text argument of a function that isn't there; these values again wherever they come back
  (the path of `/reset/{token}`, the address, SQL, an error, the answer); values for such a column (`password = ?`,
  an `INSERT`'s columns); password hashes and tokens (`eyJ…`). A body that isn't JSON or a form is text, cut at
  4 KB, and the answer's preview at 512 bytes, with the values of those names taken out.
- **Migrations**: the `.sql` files of `database/migrations` (lyn.json's `migrations`), in file-name order. **Run** does
  those not done yet, as one batch; **Rollback** undoes the last batch with the part of each file after a line
  `-- down`.

```sql
-- database/migrations/2026_12_22_090000_create_suppliers.sql
CREATE TABLE suppliers (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL);

-- down
DROP TABLE suppliers;
```

- **Queue**: jobs that wait, wait for later, run or failed, and their progress (`LYN-JOB-PROGRESS`). **Work** runs
  the ready ones; a failed job can be tried again or forgotten. A COBOL app has one queue, `default`.
- **UI kit**: **Add** copies a component of the kit into `ui/components` (lyn.json's `components`), as `lyncb ui:add`
  does, with `*> @Namespace("App.Components")`.
- **Online**: components of a GitHub repository, `lynjsx/cobol-components` unless you name another, with their demo
  and docs. An install reads every file at one commit and writes it down in `lyn-ui.lock.json` with the file's
  hashes: commit that file. Installing again at that commit must give the same file, or nothing is written. While
  Studio waits for GitHub (8 seconds at most a request), the app answers others.
  A demo is someone else's code: for a repository other than `lynjsx/cobol-components` the page asks before it runs
  one. It is compiled and drawn by a process of its own (`lyncb studio:demo`, which only Studio starts), never by the
  server: in a folder of its own as its home and working folder, with only what cobc and the C compiler need of the
  environment (no `.env`, no keys or tokens), 90 seconds to compile and 10 to run, 4 MB of output. Then it and what it
  started are stopped. One run of a demo at a time. The page shows it in `<iframe sandbox="allow-scripts">`, where it
  reaches neither Studio nor the app. That is a layer, not a container: the process runs as you.
- **CRUD**: a page in `ui/pages` (lyn.json's `pages`) that lists a table (25 rows a page, or a scrolling list), adds
  a row and deletes one, with `*> @Auth` if you tick it. A table that is there is used as it is, also under its own
  name (`Person` with a table `person`), and gets no migration. It needs a column `id`: a whole number, or text (a
  UUID, a code), also in a table `WITHOUT ROWID`. A new row's id comes from SQLite (`INTEGER PRIMARY KEY`, a
  default); else the page makes one: the next number, or 32 random hexadecimal digits. For a table that isn't there
  yet, give its fields (`name:string, price:float`): a migration that makes it is written to lyn.json's `migrations`,
  for **Run**. The name is made plural as in English (`Category`: `categories`, `Box`: `boxes`).
- **Export** turns a `.lyncb` file of the project into a `lyn-ui/v1` bundle, JSON that **Install** takes in another
  app.

## Components: the component graph

Studio reads the `.lyncb` files as they are now, with the same compiler as `lyncb check` (cobc doesn't run), so the
graph is there also while the app has mistakes.

- Every program with markup is a box: pages (with their address), the layout (`ui/pages/Layout.lyncb`) and
  components, in columns from the pages to what they draw. `NotFound` is a page without an address.
- **Renders**: an arrow from a component to each component tag in its markup, also inside `{...}`, in `.map(...)`
  and in attribute values, labelled with the attributes it gives (`title, level, children`). The layout's dashed
  arrow points to the pages it is around; a page with `*> @NoLayout` has none.
- **Props**: what a component reads from its tag, `CALL "LYN-PROP-GET" USING "title" WS-TITLE` or
  `CALL "LYN-PROP-INT" USING "level" WS-LEVEL`, with the field's type (`PIC X(60)`, `BINARY-LONG`) and its `VALUE`
  as the default. No prop is required: what the tag doesn't give leaves the field at its `VALUE`.
- **Contexts**: every `IS CONTEXT "key"` is a round box. An orange arrow goes from each component that changes the
  field (an event such as `onClick={ADD 1 TO WS-PACKS}`, a `MOVE`, `COMPUTE`, `ADD ... TO` and the like in its
  PROCEDURE DIVISION, or a `CALL` that gets the field back), a dotted one to each component that only reads it.
  The default is the `VALUE` of the first component that declares it. COBOL has no context on the server: the
  values of one request are in fields, and the session is in `LYN-SESSION-GET`.
- Click a box for its details: the props with their types and defaults, what it draws and with which attributes,
  who draws it, the layout around it, and its contexts. Clicking a context lists who writes and who reads it.
- The list on the left filters by name, address or file; scroll to zoom and drag to move. Components that nothing
  draws, and files that can't be read, are listed when nothing is selected.

`GET /_lyn/studio/api/graph` answers the same data as JSON. An `id` is the name with the file's
`*> @Namespace`, so `Site.Pages.Products.Product`; a tag that names no component has `component: null`.

```
{ components: [{ id, name, file, line, kind: "page" | "layout" | "component", route, layouts: [id],
                 props: [{ name, type, required, default }],
                 renders: [{ component, tag, props: [name], line }],
                 contexts: [{ id: "client:cart", key, kind: "client", access: "read" | "write", variable: "WS-CART" }] }],
  contexts: [{ id, key, kind, default, readers: [id], writers: [id] }],
  problems: [{ file, line, message }] }
```

Every Lyn port answers it in this shape and draws it with the same view.

## The API

Everything the page shows comes from `/_lyn/studio/api/...` as JSON: `overview`, `routes`, `graph`, `middlewares`,
`impersonation`, `db/tables`, `db/rows?table=teas`, `migrations`, `queue`, `cache`, `profiler`, `diagnostics`,
`ui/catalog`, and the calls that change something. Every Lyn port answers the same API; the
[Admin Console](admin.md) has its own.

A call that changes something sends a JSON object, or nothing: broken JSON, a list or a text is `400 Send a JSON
object`. A field that turns something on (`allowWrite`, `force`, `all`, `virtual`, `auth`) is `true` (also `1` and
`"1"`); `false`, `0`, `"0"`, `""` and `null` are off, and anything else (`"yes"`, `2`, `[1]`) is `422`. A `commit` for
`ui/remote/install` is a commit id (40 hexadecimal digits) or nothing: never the branch's newest code in its place.
