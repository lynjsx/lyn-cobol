# Files

Files that a program writes are in `data/storage`, where no address leads. A signed address lets somebody fetch one:

```cobol
*> @Endpoint(POST, "/api/teas/export")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-EXPORT-TEAS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-CSV             PIC X(60000) VALUE SPACES.
       01 WS-URL             PIC X(400) VALUE SPACES.
       01 WS-OUT             PIC X(600) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-CSV-FROM-QUERY" USING "SELECT sku, name FROM teas ORDER BY sku" "[]" WS-CSV
           CALL "LYN-STORAGE-PUT" USING "exports/teas.csv" WS-CSV
           IF RETURN-CODE NOT = 0
               CALL "LYN-RES-JSON-STATUS" USING 500 '{"error":"Not written"}'
               GOBACK
           END-IF
           CALL "LYN-STORAGE-URL" USING "exports/teas.csv" 600 WS-URL
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "url" WS-URL
           CALL "LYN-RES-JSON" USING WS-OUT
           GOBACK.
       END PROGRAM API-EXPORT-TEAS.
```

The address works for 600 seconds, for everybody who has it.

## Read one back

```cobol
*> @Endpoint(GET, "/api/terms")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-TERMS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-TEXT            PIC X(4000) VALUE SPACES.
       01 WS-FOUND           BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-STORAGE-GET" USING "terms.txt" WS-TEXT WS-FOUND
           IF WS-FOUND = 0
               MOVE "Pay within 14 days." TO WS-TEXT
               CALL "LYN-STORAGE-PUT" USING "terms.txt" WS-TEXT
           END-IF
           CALL "LYN-RES-TEXT" USING 200 WS-TEXT
           GOBACK.
       END PROGRAM API-TERMS.
```

A path with `..` or through a link out of the folder is refused: `RETURN-CODE` isn't 0.

## Files for everybody

What is in `public/` has an address: `public/logo.svg` is `/logo.svg`.

## Uploads

**COBOL programs can't read an uploaded file yet.** A multipart form arrives, and `LYN-BODY-GET` gives its text fields,
but there is no call for the files in it.
