# Endpoints

An address that answers with data instead of a page.

```cobol
*> @Endpoint(GET, "/api/teas/{sku}")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-TEA.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-ARGS            PIC X(60)  VALUE "[]".
       01 WS-ROW             PIC X(600) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-PARAM-GET" USING "sku" WS-SKU
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-SKU
           CALL "LYN-DB-ONE" USING "SELECT sku, name, price FROM teas WHERE sku = ?" WS-ARGS WS-ROW
           IF WS-ROW = SPACES
               CALL "LYN-RES-JSON-STATUS" USING 404 '{"error":"No such tea"}'
           ELSE
               CALL "LYN-RES-JSON" USING WS-ROW
           END-IF
           GOBACK.
       END PROGRAM API-TEA.
```

```bash
curl http://127.0.0.1:8080/api/teas/mug
```

The method is `GET`, `POST`, `PUT`, `PATCH` or `DELETE`. Another method on the same address gets 405.

## What was sent

`LYN-BODY-GET` reads a field of a JSON body, a form, or the text fields of a multipart form. A body that says it is JSON
and isn't is answered with 400, and your program doesn't run:

```cobol
*> @Endpoint(POST, "/api/teas")
*> @RateLimit(30, 60)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-ADD-TEA.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-NAME            PIC X(80)  VALUE SPACES.
       01 WS-ARGS            PIC X(200) VALUE "[]".
       01 WS-ID              BINARY-DOUBLE VALUE 0.
       01 WS-OUT             PIC X(200) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-BODY-GET" USING "sku" WS-SKU
           CALL "LYN-BODY-GET" USING "name" WS-NAME
           IF WS-SKU = SPACES OR WS-NAME = SPACES
               CALL "LYN-RES-JSON-STATUS" USING 422 '{"error":"sku and name, please"}'
               GOBACK
           END-IF
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-SKU
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-NAME
           CALL "LYN-DB-EXEC" USING "INSERT OR IGNORE INTO teas (sku, name, price) VALUES (?, ?, 0)" WS-ARGS
           CALL "LYN-DB-LAST-ID" USING WS-ID
           CALL "LYN-JSON-SET-INT" USING WS-OUT "id" WS-ID
           CALL "LYN-RES-JSON-STATUS" USING 201 WS-OUT
           GOBACK.
       END PROGRAM API-ADD-TEA.
```

```bash
curl -X POST http://127.0.0.1:8080/api/teas -H 'Content-Type: application/json' -d '{"sku":"rooibos","name":"Rooibos"}'
```

## A change

```cobol
*> @Endpoint(PATCH, "/api/teas/{sku}")
*> @RateLimit(30, 60)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-RENAME-TEA.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-NAME            PIC X(80)  VALUE SPACES.
       01 WS-ARGS            PIC X(200) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-PARAM-GET" USING "sku" WS-SKU
           CALL "LYN-BODY-GET" USING "name" WS-NAME
           CALL "LYN-JSON-ARR2" USING WS-NAME WS-SKU WS-ARGS
           CALL "LYN-DB-EXEC" USING "UPDATE teas SET name = ? WHERE sku = ?" WS-ARGS
           IF RETURN-CODE = 0
               CALL "LYN-RES-JSON-STATUS" USING 404 '{"error":"No such tea"}'
           ELSE
               CALL "LYN-RES-JSON" USING '{"ok":true}'
           END-IF
           GOBACK.
       END PROGRAM API-RENAME-TEA.
```

## Other answers

| | |
|---|---|
| `LYN-RES-JSON` | JSON with status 200 |
| `LYN-RES-JSON-STATUS` | JSON with another status |
| `LYN-RES-TEXT` | a status and plain text |
| `LYN-RES-CSV` | a file name and CSV, as a download |
| `LYN-PAGE-REDIRECT` | another address of this app |
| `LYN-RPC-THROW` | status 400 and `{"error": "..."}` |

```cobol
*> @Endpoint(GET, "/api/teas.csv")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-TEAS-CSV.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-CSV             PIC X(60000) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-CSV-FROM-QUERY" USING "SELECT sku, name, price FROM teas ORDER BY sku" "[]" WS-CSV
           CALL "LYN-RES-CSV" USING "teas.csv" WS-CSV
           GOBACK.
       END PROGRAM API-TEAS-CSV.
```

## Guards

`@Auth`, `@Permission` and `@RateLimit` work above endpoints too, and answer 401, 403 and 429 as JSON. Without one an
endpoint is open to everybody.

Except for `GET` and `HEAD`, requests that a browser sends from another site get 403.

## Is the server up?

`/_lyn/health` answers `{"ok":true}` without touching the app.
