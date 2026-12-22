# Changes for existing apps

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
- **Jobs** need a program with `@Job`. `LYN-QUEUE-COMPLETE` is gone.
- **Requests** over 1 MB (uploads: 50 MB), or with malformed headers, are refused.
- **Admin Console:** password and token columns are never exported.
- **Development tools:** Studio, reloading and the Admin Console without signing in are closed to visitors who come
  [through a tunnel or proxy](security.md#in-development). Sessions of the console's quick sign-in ended.
