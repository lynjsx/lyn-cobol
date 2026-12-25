# Changes for existing apps

- **A folder without an app is refused** by `serve`, `check`, `migrate` and the others: one that has no `lyn.json` in it or above it, and
  no source files in `ui/` or `src/`. For an app that is laid out in another way and has no `lyn.json`, make one with `{}` in it.
- **An option that a command doesn't know is an error**, and so is one word too many. They were ignored before.
- **`lyncb new`** makes an app with a sign-in; `--minimal` makes one without.
- **Studio's "Create CRUD" for the table of the accounts** makes a page for the role `admin`. An unknown type of a field is an error; it was
  text before.
- **Functions:** a browser can only call what browser code calls. Others answer 404, also with `@Public`.
- **Annotations:** misspelled, misplaced or unreadable ones are errors, also in other kinds of comment.
- **`check` finds more:** unknown fields, programs, components and permissions stop the app from starting.
- **Fields start anew:** `WORKING-STORAGE` has its `VALUE`s again for every request. Keep things in the database,
  the session or the cache.
- **Sessions:** everybody signs in once more. Set `auth.table` in `lyn.json` so that changed accounts count at once.
- **Guards** also work above components, and `@Permission` and `@RateLimit` above pages.
- **Production** needs an `APP_KEY` of 32 characters or more. The built-in keys are gone.
- **Passwords:** `LYN_PBKDF2_ITERS` can't ask for fewer than 600,000 rounds. Old hashes still work;
  `LYN-AUTH-NEEDS-REHASH` says which to make anew.
- **Endpoints** refuse requests from other sites, except GET and HEAD.
- **Jobs** need a program with `@Job`. `LYN-QUEUE-COMPLETE` is gone. A job that began while a request had a transaction
  open could run twice, when that transaction was undone; it runs once now.
- **Requests** over 1 MB (uploads: 50 MB), or with malformed headers, are refused.
- **Project layout:** nothing has to change; `src/` and `data/` still work, with a one-line notice. To move:
  `git mv src ui`, the database to `database/app.sqlite` (set `"database"` to it), `data/storage` to `storage/`, then
  delete `data/`, and the notices go away. See [Project structure](project-structure.md#upgrading-an-existing-project).
- **A second extension:** files that end in `.lcob` are source files too, like those in `.lyncb`. They were ignored
  before: rename one in `ui/` that isn't Lyn. New components end in `.lyncb` unless lyn.json says
  [`"extension": "lcob"`](project-structure.md#file-extensions).
- **Admin Console:** new pages, the same in every Lyn port: a tab for each group, Access Control and Docs. With a
  users table it asks for a sign-in, of administrators only. `api/call` and `api/rbac/mutate` are gone: the page calls
  `api/invoke` and the new Access Control actions. `api/export.csv?table=` still gives a table as CSV, for scripts,
  without password and token columns. `lyncb admin:hash` prints `LYN_ADMIN_PASSWORD_HASH`. `@Admin`'s `label` and
  `renderer` still work; the new names are `title` and `type`.
- **Studio** has the page every Lyn port shares, with the database, the queue, the cache, migrations and the UI kit.
- **Development tools:** Studio, reloading and the Admin Console without signing in are closed to visitors who come
  [through a tunnel or proxy](security.md#in-development). Sessions of the console's quick sign-in ended.
- **The console through a tunnel** with `LYN_ADMIN_PASSWORD`, in development: name the tunnel in `LYN_ADMIN_HOSTS`. The
  console answers a name it doesn't know with 403, which says what to write.
- **Values longer than their field:** a list of SQL values that its field cut is no JSON any more. Such a statement
  doesn't run (`RETURN-CODE` is -1, a query gives no rows) and the log says so; it used to run with NULL for each value.
  `LYN-QUEUE-PUSH` gives -1 for such values. A list that grew past its field with `LYN-JSON-ADD` became an empty one, so
  the values added after it stood in the wrong places; now it isn't JSON any more either, with the same results.
- **`LYN-DB-EXEC` with more than one statement** runs none of them: `RETURN-CODE` is -1, and the log says why. It used
  to run the first and leave out the others without a word. `LYN-DB-EXEC-SCRIPT` runs several.
- **Numbers** that a `BINARY-LONG` can't hold: `LYN-RPC-ARG-INT` makes the call fail with 422 and "The number ... is too
  large". It used to give the program another number. Read larger ones with `LYN-RPC-ARG-STR`. `LYN-QUERY-INT` and
  `LYN-PARAM-INT` give 0 for such a number: `LYN-QUERY-GET` and `LYN-PARAM-GET` give its text.
- **Prefilled fields:** a `<textarea value={...}>` in a condition or a row was empty as soon as the page had loaded; it
  keeps its text now. What a visitor typed before the page's JavaScript ran [stays](forms.md), in an `<input>` too.
- **Rows with a `key`** keep the focus when they move. A component whose code fails doesn't stop the others.
  `<script>` and `<base>` in a part that the browser draws [are left out](components.md#markup).
- **While you work,** an open page shows every change in `ui/`, `lyn.json` and `.env`. It missed those in markup alone,
  and a static page that got its first state or event did nothing until it was loaded again.
- **Errors in development:** why the app doesn't compile is shown only in the terminal and in a browser on this
  computer. Everybody else, also through a tunnel, gets [a plain page with status 500](security.md#in-development). A
  function or an API gets JSON; it used to be the page.
- **Mistakes while a program runs,** such as a subscript outside its table, are answered with status 500; the connection
  was cut before. The terminal names the line of your `.lyncb` file, also for SQL that fails; it was the line of the
  COBOL made from it. A job that stops this way has failed, and is tried again like any other.
- **JSON** with half of a surrogate pair (`"\ud800"`) is answered with 400: it is no character. An endpoint that gets JSON
  which is cut off or wrong answers with 400, too; it ran with an empty body.
- **`.env` and `lyn.json`** that are there but can't be read stop the start. Such an `.env` counted as missing, so the
  app ran in development. An empty `LYN_ENV` doesn't hide `APP_ENV` any more.
- **A comment behind a value in `.env`** (`LYN_ENV=production # live`) isn't part of the value any more, and a byte order
  mark in front of the file is skipped: both started a production app in development. A value with ` #` in it needs
  quotes now.
- **`LYN_ENV=staging`,** or any name that Lyn doesn't know, is production; it was development. Development is
  `development`, `dev`, `local`, `test`, `testing`, or nothing set.
- **`@Scheduled`** with a time that can't be read doesn't stop the app any more: that program never runs, the start and
  Studio say so, and `lyncb check` fails on it as before.
- **An app starts without its database** when the file can't be read; it used to stop. Pages that need it answer 500, and
  the app goes on when [the file is there again](database.md). A database that disappears while the app runs isn't made
  anew any more. Watch `/_lyn/health` and a page that reads something.
- **The Admin Console without its database** answers 503, and its page 403, for accounts of the app.
- **Migrations** are one transaction: a file with `BEGIN`, `COMMIT` or `ROLLBACK` is refused. Take these lines out.
- **Live events of tables:** `UPDATE OR IGNORE t`, `UPDATE main.t` and the statements of a script tell pages with
  `table:t` too.
- **A page reads why a job failed** (`last_error` of `LYN-QUEUE-LIST`) only when the job said it with `LYN-RPC-THROW`;
  for anything else it is `The job failed`. The reason is in the terminal and in Studio.
- **Live values:** a page that missed more events than are kept gets the last value of each channel; it went on with an old
  one before. A program of your own that asks `/_lyn/live` gets an event with `"payload": null` first then, and after a
  restart of the server: read your values again.
- **`@RateLimit`** counts an IPv6 visitor by their network (/64). Behind your own web servers the last address in
  `X-Forwarded-For` that isn't one of theirs counts, also with a port behind it.
- **`LYN-VALIDATE`:** `email` and `url` refuse blanks and line breaks, and no text with a NUL in it is right.
- **Permissions:** while their tables can't be read nobody has any. A denial that couldn't be read counted as none.
- **Cache in Redis:** keys start with `lyn:cache:`, and emptying the cache deletes only those. What was cached before
  isn't found any more, and stays in Redis until it expires or you delete it.
- **Schedules:** a program that ended the server's process isn't started again in the same minute.
- **Two pages for the same addresses** (`ui/pages/x/[id].lyncb` and `ui/pages/x/[slug].lyncb`) are an error that names
  both. Only one of them ever answered: delete the other.
- **A page that Studio made for a table** is yours and stays as it is. Make it again (**CRUD**, with "Overwrite") for what
  is new: whole numbers past 9,007,199,254,740,992 were shown, and deleted, as the one beside them; a row that a trigger
  left out counted as added; an empty number was stored as an empty text. The delete function takes the id as text.
- **Studio's demos** of other repositories run only where the system can confine them: [what they may
  do](studio.md#demos-of-others).
- **0.4.1, values that a visitor may not see:** when one condition asked the server and the state,
  `{WS-OPEN = "Y" && WS-MAY = 1 ? WS-PHONE : null}` or `IF WS-MAY = 1 AND WS-OPEN = "Y"`, the page didn't show `WS-PHONE` to those
  with `WS-MAY` 0, but its source had it. The same for what follows a `RETURN` for them, `IF WS-MAY = 0 RETURN (...) END-IF`, in a
  component with state. Now it [isn't sent](browser-code.md#what-is-sent). Nothing has to change; an `IF` like that in a loop or a
  paragraph that changes `WS-MAY` is an error, which says what to do.
