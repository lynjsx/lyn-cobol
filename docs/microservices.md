# Endpoints, jobs and schedules

## An endpoint

```cobol
*> @Endpoint(GET, "/api/hello")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-HELLO.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-NAME            PIC X(40)  VALUE "world".
       01 WS-OUT             PIC X(200) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-QUERY-GET" USING "name" WS-NAME
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "hello" WS-NAME
           CALL "LYN-RES-JSON" USING WS-OUT
           GOBACK.
       END PROGRAM API-HELLO.
```

Form posts from another site are refused. Build JSON with `LYN-JSON-*`, not with `STRING`.

## Jobs and the clock

```cobol
*> @Endpoint(POST, "/api/report")
*> @Auth
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-REPORT.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-JOB             BINARY-DOUBLE VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-QUEUE-PUSH" USING "make_report" "[""December""]" WS-JOB
           CALL "LYN-RES-JSON" USING "{""ok"":true}"
           GOBACK.
       END PROGRAM API-REPORT.

*> @Job("make_report")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. MAKE-REPORT.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-MONTH           PIC X(20)  VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-MONTH
           CALL "LYN-JOB-PROGRESS" USING 50 "Half way"
           CALL "LYN-RPC-RETURN-TEXT" USING WS-MONTH
           GOBACK.
       END PROGRAM MAKE-REPORT.

*> @Scheduled("30 8 * * 1-5")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. EVERY-MORNING.

       PROCEDURE DIVISION.
           DISPLAY "Good morning"
           GOBACK.
       END PROGRAM EVERY-MORNING.
```

- `lyncb serve` runs jobs and schedules itself. COBOL runs one program at a time, so **visitors wait while a job runs**.
  For long work set `LYN_JOBS=off` for the server and start `lyncb queue:work`. That process runs jobs only: with
  `LYN_JOBS=off` nothing runs `@Scheduled` programs.
- A job gets 300 seconds; every `LYN-JOB-PROGRESS` starts them anew. After that another worker may take the job over,
  and what the first one still reports is dropped. So a job can run twice: write it so that this does no harm.
- A job that fails is tried 3 times, with 10 and then 20 seconds between. After that its status is `dead`.
- Each server runs the schedule: with two servers, a `@Scheduled` program runs twice.

## Settings

| | |
|---|---|
| `LYN_JOBS` | `on` or `off` |
| `MAIL_DRIVER` | `log` (a file; the default in development), `smtp`, `none` (the default in production) |
| `MAIL_FROM`, `SMTP_HOST`, `SMTP_PORT` | for `smtp`: a relay on this computer or network, without TLS |
| `CACHE_DRIVER` | `memory`, `file`, `redis` |
| `REDIS_HOST`, `REDIS_PORT` | for `redis` |

## Only in C

Signed requests between services, the check of outbound addresses, OAuth helpers, S3 signatures, migrations, and
priorities, delays and unique keys of jobs are in `src/c`, with tests for most. COBOL programs can't call them yet.
