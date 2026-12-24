# Limits

## How much at once

**COBOL runs one program at a time.** While one waits for a slow query, the other visitors wait too. So:

- keep queries short, and add indexes
- cache what takes long: [Cache](cache.md)
- give long jobs `lyncb queue:work`: [Jobs and schedules](queue-and-schedule.md#long-jobs)

Files in `public/` and `/_lyn/health` don't wait.

| | |
|---|---|
| connections at a time | 256 |
| a request | 1 MB, with files 50 MB |
| calls in one batch from the browser | 100 |
| live channels in one request | 32 |
| a line of COBOL | 512 characters |
| `IF`, `PERFORM` and `EVALUATE` in one another | 200 deep |
| one expression in markup | 500 operators in a row, 400 brackets or `? :` in one another |

## Fields have a size

An answer from the database, or a piece of JSON, that is longer than its field leaves the field empty. The log says:

```text
[lyn] LYN-DB-QUERY: the answer is 9120 characters and the field has room for 8000; it is left empty.
```

A list or object that grows past its field with [`LYN-JSON-ADD` or `LYN-JSON-SET`](json-dates-money.md#build-json) isn't
JSON any more: what you add after that is left out, and a statement or a job with these values doesn't run
(`RETURN-CODE` is -1, or the job's number).

Text from a visitor is cut at the end of the field, never in the middle of a character.

`WORKING-STORAGE` has its `VALUE`s again for every request. Nothing stays in a field between two visitors.

## Not there yet

- reading uploaded files in COBOL
- a row out of a list in COBOL: see [Row by row](database.md#row-by-row)
- deleting a cache entry
- mail over TLS, HTML mail
- sign-in with other sites, second factors
- databases other than SQLite
- job priorities and delays, from COBOL
- several servers that share live channels or the schedule

## Not in markup

See [Not possible](components.md#not-possible) for what the compiler refuses.
