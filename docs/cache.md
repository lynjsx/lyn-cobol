# Cache

Keep an answer that takes long to work out:

```cobol
*> @Endpoint(GET, "/api/tea-stats")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-TEA-STATS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-STATS           PIC X(200) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-CACHE-GET" USING "tea-stats" WS-STATS
           IF WS-STATS = SPACES
               CALL "LYN-DB-ONE" USING "SELECT COUNT(*) AS teas, AVG(price) AS price FROM teas" "[]" WS-STATS
               CALL "LYN-CACHE-SET" USING "tea-stats" WS-STATS 600
           END-IF
           CALL "LYN-RES-JSON" USING WS-STATS
           GOBACK.
       END PROGRAM API-TEA-STATS.
```

The last value is how many seconds it lasts. The cache holds text; JSON is text too.

## One value for each visitor

Put the account into the key, or one visitor sees what is another's:

```text
STRING "cart:" FUNCTION TRIM(WS-MY-ID) DELIMITED BY SIZE INTO WS-KEY
CALL "LYN-CACHE-SET" USING WS-KEY WS-CART 600
```

## Where it is

| `CACHE_DRIVER` | |
|---|---|
| `memory` | in the server; the default, gone after a restart |
| `file` | `.lyn-cache/data` |
| `redis` | `REDIS_HOST` and `REDIS_PORT`; several servers share it |

There is no call to delete an entry. Set it again with the new value, or let it run out.
