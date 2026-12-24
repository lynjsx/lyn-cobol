# Jobs and schedules

## Work for later

Put a job into the queue, and answer the visitor at once:

```cobol
*> @Endpoint(POST, "/api/letters")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-LETTERS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-VALUES          PIC X(200) VALUE "[]".
       01 WS-JOB             BINARY-DOUBLE VALUE 0.
       01 WS-OUT             PIC X(100) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-JSON-ADD" USING WS-VALUES "December"
           CALL "LYN-QUEUE-PUSH" USING "write_letters" WS-VALUES WS-JOB
           CALL "LYN-JSON-SET-INT" USING WS-OUT "job" WS-JOB
           CALL "LYN-RES-JSON-STATUS" USING 202 WS-OUT
           GOBACK.
       END PROGRAM API-LETTERS.

*> @Job("write_letters")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. WRITE-LETTERS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-MONTH           PIC X(20)  VALUE SPACES.
       01 WS-NUMBER          BINARY-DOUBLE VALUE 0.
       01 WS-I               PIC 9(3)   VALUE 0.
       01 WS-PERCENT         BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-MONTH
           CALL "LYN-JOB-ID" USING WS-NUMBER
           PERFORM VARYING WS-I FROM 1 BY 1 UNTIL WS-I > 4
               COMPUTE WS-PERCENT = WS-I * 25
               CALL "LYN-JOB-PROGRESS" USING WS-PERCENT "Writing"
           END-PERFORM
           CALL "LYN-RPC-RETURN-TEXT" USING WS-MONTH
           GOBACK.
       END PROGRAM WRITE-LETTERS.
```

- Values arrive in their order, as in a server function.
- `LYN-RPC-THROW` makes the job fail. It is tried 3 times, with 10 and then 20 seconds between. After that it is `dead`.
- `RETURN-CODE` doesn't: after `LYN-DB-EXEC` it is how many rows changed, so a job may well end with one that isn't 0.
- A job can run twice, for example after a crash. Write it so that this does no harm.
- When the database is away at the moment a job ends, the worker writes the end down as soon as it is back, and doesn't
  run the job again. A worker that stops before that can't: the job runs once more later.
- Values that aren't whole JSON, such as a list that is longer than its field, aren't queued: the job's number is -1.
  A job that is in the table with such values fails, and its program doesn't run.
- A job has 300 seconds; every `LYN-JOB-PROGRESS` starts them anew.

## What is in the queue

```cobol
*> ui/pages/JobList.lyncb
*> @Auth
       IDENTIFICATION DIVISION.
       PROGRAM-ID. JobList.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-STATS           PIC X(200) VALUE "{}" IS JSON.
       01 WS-JOBS            PIC X(32000) VALUE "[]" IS JSON.

       PROCEDURE DIVISION.
           CALL "LYN-QUEUE-STATS" USING WS-STATS
           CALL "LYN-QUEUE-LIST" USING WS-JOBS
           RETURN (
               <main>
                   <p>{WS-STATS.pending} wait, {WS-STATS.running} run, {WS-STATS.dead} failed</p>
                   <ul>{WS-JOBS.map((j) => (<li key={j.id}>{j.type}: {j.status} {j.progress}%</li>))}</ul>
               </main>
           ).
       END PROGRAM JobList.
```

`LYN-QUEUE-LIST` gives the last 30 jobs of everybody, with `id`, `type`, `payload`, `status`, `progress`,
`progress_msg`, `result`, `last_error` and `attempts`. Show it to staff only. `last_error` is the text of the job's
`LYN-RPC-THROW`, which is meant for whoever asked for the job; for anything else that went wrong it is `The job failed`,
in development too. The reason is in the terminal and in [Studio](studio.md).

```bash
lyncb queue:stats
```

## By the clock

```cobol
*> @Scheduled("30 8 * * 1-5")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. SWEEP-NOTES.

       PROCEDURE DIVISION.
           CALL "LYN-DB-EXEC" USING "DELETE FROM notes WHERE title = ''" "[]"
           GOBACK.
       END PROGRAM SWEEP-NOTES.
```

Minute, hour, day, month, day of the week: 8:30 from Monday to Friday, in the time zone of the server.

| | |
|---|---|
| `0 2 * * *` | at 2:00 every night |
| `*/15 * * * *` | every 15 minutes |
| `0 9 1 * *` | at 9:00 on the first of the month |

`lyncb schedule:list` shows them, and [Studio](studio.md#activity) when each runs next and how it went; **Run now** there
runs one at once. Each server runs the schedule: with two servers, a program runs twice.

- `LYN-RPC-THROW` makes a run fail, with its message in the log and in Studio; `RETURN-CODE` doesn't, as in a job. The
  other programs of that minute still run.
- A time that can't be read (`61 * * * *`) stops only its own program: the start, `schedule:list` and Studio say so, the
  others run, and `lyncb check` fails on it.
- An error of the COBOL runtime ends the process, and `lyncb serve` starts another one. That one doesn't run the
  program again in the same minute, and [waits a little](deploying.md#3-keep-it-running) before it runs jobs and
  scheduled programs again.
- A program that still runs when its minute comes again is left out that time.
- Commit what you began: a transaction that is open at the end is undone.

## Long jobs

COBOL runs one program at a time, so **visitors wait while a job runs in the server**. Give long work a process of
its own:

```bash
LYN_JOBS=off lyncb serve
lyncb queue:work
```

- `queue:work` runs jobs only. With `LYN_JOBS=off` nothing runs `@Scheduled` programs.
- `lyncb queue:work --once` ends when nothing waits.
- It needs a database in a file, not `:memory:`.
