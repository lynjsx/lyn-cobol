# Live values

A field with `IS LIVE` follows a channel. When a program sends to it, every open page shows the new value:

```cobol
*> ui/pages/Scoreboard.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Scoreboard.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SCORE           PIC 9(6)   VALUE 0 IS LIVE "score".

       PROCEDURE DIVISION.
           RETURN ( <main><h1 id="score">{WS-SCORE}</h1></main> ).
       END PROGRAM Scoreboard.

*> @Init
       IDENTIFICATION DIVISION.
       PROGRAM-ID. LIVE-SCORE.

       PROCEDURE DIVISION.
           CALL "LYN-LIVE-ALLOW" USING "score" "public"
           GOBACK.
       END PROGRAM LIVE-SCORE.

*> @Endpoint(POST, "/api/score")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-SCORE.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-POINTS          PIC X(6)   VALUE "0".

       PROCEDURE DIVISION.
           CALL "LYN-BODY-GET" USING "points" WS-POINTS
           CALL "LYN-LIVE-EMIT" USING "score" WS-POINTS
           CALL "LYN-RES-JSON" USING '{"ok":true}'
           GOBACK.
       END PROGRAM API-SCORE.
```

## Who may listen

Nobody, until `LYN-LIVE-ALLOW` says so:

| | |
|---|---|
| `"public"` | everybody |
| `"auth"` | who is signed in |
| `"role:staff"` | accounts with this role |
| `"owner"` | for `"user:*"`: account 7 may listen to `user:7`; for `"job:*"`: who queued the job |

`"orders:*"` is every channel that starts with `orders:`.

## Good to know

- The browser asks every few seconds. Other programs can read a stream at `/_lyn/live?channel=score&stream=1`. To go on
  after a break, add `&since=` with the `id` of the last event.
- A value goes out at once, also in a transaction. Send it after the `COMMIT`: else open pages show what a `ROLLBACK`
  takes back.
- Pages that are open while the server starts again go on with the next event. The last 500 to 1,000 events are kept. Who
  slept through more than that still gets the last value of each channel. After a restart nobody knows it: the page keeps
  what it shows until the next event. Both times `/_lyn/live` first gives an event with `"payload": null` for each channel,
  for programs of your own.
- The value is not stored. For a new visitor, read the current one from the database in the page.
- [Studio](studio.md#activity) shows the channels and the last events, and can send one.
- Messages are kept in the memory of one server. Two servers don't hear each other, and a job in `lyncb queue:work`
  can't send to the pages.
