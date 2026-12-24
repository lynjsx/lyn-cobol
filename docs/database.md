# Database

SQLite. `lyn.json` names the file:

```json
{ "name": "Tea shop", "database": "database/app.sqlite" }
```

`":memory:"` keeps everything in memory until the server stops.

An app starts without its database too, when the file is damaged or can't be opened: the terminal and Studio say why,
pages that need none work, and a page or function that asks for it answers 500. Lyn looks again before each request, so
the app goes on without a restart when the file is mended or [another is put in its place](deploying.md#copies); `@Init`
programs run then, as at a start. A file that was there and is gone counts as an error: no empty one is made while the
app runs.

## Tables

Programs with `@Init` run at every start, before the first visitor:

```cobol
*> ui/Tables.lyncb
*> @Init
       IDENTIFICATION DIVISION.
       PROGRAM-ID. TEA-TABLES.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-COUNT           BINARY-DOUBLE VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-DB-EXEC-SCRIPT" USING
               "CREATE TABLE IF NOT EXISTS teas (sku TEXT PRIMARY KEY, name TEXT NOT NULL, price REAL NOT NULL, stock INTEGER NOT NULL DEFAULT 10);"
           CALL "LYN-DB-EXEC-SCRIPT" USING
               "CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY, owner_id TEXT, title TEXT NOT NULL);"
           CALL "LYN-DB-SCALAR-INT" USING "SELECT COUNT(*) FROM teas" "[]" WS-COUNT
           IF WS-COUNT = 0
               CALL "LYN-DB-EXEC-SCRIPT" USING
                   "INSERT INTO teas (sku, name, price) VALUES ('assam','Assam',3.9),('sencha','Sencha',4.5),('mug','Mug',12);"
           END-IF
           GOBACK.
       END PROGRAM TEA-TABLES.
```

## Rows on a page

```cobol
*> ui/pages/Teas.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Teas.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ROWS            PIC X(8000) VALUE "[]" IS JSON.

       PROCEDURE DIVISION.
           CALL "LYN-DB-QUERY" USING "SELECT sku, name, price FROM teas ORDER BY name" "[]" WS-ROWS
           RETURN (
               <main>
                   <h1>{WS-ROWS.length} teas</h1>
                   <ul>{WS-ROWS.map((t) => (<li key={t.sku}><a href={"/teas/" & t.sku}>{t.name}</a> {Fmt.money(t.price, "$")}</li>))}</ul>
                   {WS-ROWS.length = 0 ? <p>Nothing yet.</p> : null}
               </main>
           ).
       END PROGRAM Teas.
```

**The field must be long enough.** An answer that doesn't fit leaves the field empty (`[]`), and the log says how many
characters it has. Use `LIMIT`, and name the columns instead of `*`.

## Values

Every `?` takes a value from a JSON list, in order. Never build SQL from a visitor's text with `STRING`.

```cobol
*> @Endpoint(GET, "/api/cheap")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-CHEAP.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-MAX             PIC X(10)  VALUE "5".
       01 WS-STOCK           BINARY-DOUBLE VALUE 1.
       01 WS-ARGS            PIC X(100) VALUE "[]".
       01 WS-ROWS            PIC X(4000) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-QUERY-GET" USING "max" WS-MAX
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-MAX
           CALL "LYN-JSON-ADD-INT" USING WS-ARGS WS-STOCK
           CALL "LYN-DB-QUERY" USING
               "SELECT sku, price FROM teas WHERE price <= CAST(? AS REAL) AND stock >= ? ORDER BY price"
               WS-ARGS WS-ROWS
           CALL "LYN-RES-JSON" USING WS-ROWS
           GOBACK.
       END PROGRAM API-CHEAP.
```

For one or two texts there is a shortcut: `CALL "LYN-JSON-ARR1" USING WS-SKU WS-ARGS`, or `LYN-JSON-ARR2` with two.

## The calls

| | |
|---|---|
| `LYN-DB-QUERY` | all rows, as a list |
| `LYN-DB-ONE` | the first row, as an object; spaces when there is none |
| `LYN-DB-SCALAR-INT` | the first column of the first row, as a number |
| `LYN-DB-EXEC` | changes something, in one statement |
| `LYN-DB-LAST-ID` | the `id` of the last `INSERT` |
| `LYN-DB-EXEC-SCRIPT` | several statements, without values |
| `LYN-CSV-FROM-QUERY` | rows as CSV |

After `LYN-DB-EXEC`, `RETURN-CODE` is the number of rows that changed, or negative when the statement failed.

## All or nothing

```cobol
*> @Endpoint(POST, "/api/buy/{sku}")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-BUY.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-ARGS            PIC X(60)  VALUE "[]".
       01 WS-CHANGED         BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-PARAM-GET" USING "sku" WS-SKU
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-SKU
           CALL "LYN-DB-EXEC" USING "BEGIN IMMEDIATE" "[]"
           CALL "LYN-DB-EXEC" USING "UPDATE teas SET stock = stock - 1 WHERE sku = ? AND stock > 0" WS-ARGS
           MOVE RETURN-CODE TO WS-CHANGED
           IF WS-CHANGED NOT = 1
               CALL "LYN-DB-EXEC" USING "ROLLBACK" "[]"
               CALL "LYN-RES-JSON-STATUS" USING 409 '{"error":"Sold out"}'
               GOBACK
           END-IF
           CALL "LYN-DB-EXEC" USING "INSERT INTO notes (title) VALUES ('Sold ' || ?)" WS-ARGS
           CALL "LYN-DB-EXEC" USING "COMMIT" "[]"
           CALL "LYN-RES-JSON" USING '{"ok":true}'
           GOBACK.
       END PROGRAM API-BUY.
```

A transaction that is still open when the request ends is rolled back, and the log says so.

## Row by row

COBOL can't take a row out of a list. Let SQL do the sums, or walk through the table by its key:

```cobol
*> @Endpoint(GET, "/api/stock-report")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-STOCK-REPORT.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-SKU             PIC X(20)  VALUE SPACES.
       01 WS-ARGS            PIC X(60)  VALUE SPACES.
       01 WS-ROW             PIC X(400) VALUE SPACES.
       01 WS-STOCK           BINARY-DOUBLE VALUE 0.
       01 WS-TOTAL           BINARY-DOUBLE VALUE 0.
       01 WS-LAST            PIC 9(1)   VALUE 0.
       01 WS-OUT             PIC X(100) VALUE "{}".

       PROCEDURE DIVISION.
           PERFORM NEXT-TEA UNTIL WS-LAST = 1
           CALL "LYN-JSON-SET-INT" USING WS-OUT "stock" WS-TOTAL
           CALL "LYN-RES-JSON" USING WS-OUT
           GOBACK.
       NEXT-TEA.
           CALL "LYN-JSON-ARR1" USING WS-SKU WS-ARGS
           CALL "LYN-DB-ONE" USING "SELECT sku, stock FROM teas WHERE sku > ? ORDER BY sku LIMIT 1" WS-ARGS WS-ROW
           IF WS-ROW = SPACES
               MOVE 1 TO WS-LAST
           ELSE
               CALL "LYN-JSON-FIELD" USING WS-ROW "sku" WS-SKU
               CALL "LYN-JSON-INT" USING WS-ROW "stock" WS-STOCK
               ADD WS-STOCK TO WS-TOTAL
           END-IF.
       END PROGRAM API-STOCK-REPORT.
```

## Changing a table later

Put a `.sql` file in `database/migrations`, named so that file-name order is the order to run them in; the part
after a line `-- down` undoes it. `lyncb migrate` runs the new ones (also in production, before the server starts),
`lyncb migrate --rollback` undoes the last run (both are one transaction: `BEGIN`, `COMMIT` and `ROLLBACK` can't stand in
such a file), and [Studio](studio.md#what-the-tabs-do)'s Migrations tab does the
same in development. An `@Init` program works too: add a column after looking whether it is there:

```cobol
*> @Init
       IDENTIFICATION DIVISION.
       PROGRAM-ID. ADD-ORIGIN.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-THERE           BINARY-DOUBLE VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-DB-EXEC-SCRIPT" USING
               "CREATE TABLE IF NOT EXISTS suppliers (id INTEGER PRIMARY KEY, name TEXT NOT NULL);"
           CALL "LYN-DB-SCALAR-INT" USING
               "SELECT COUNT(*) FROM pragma_table_info('suppliers') WHERE name = 'origin'" "[]" WS-THERE
           IF WS-THERE = 0
               CALL "LYN-DB-EXEC-SCRIPT" USING "ALTER TABLE suppliers ADD COLUMN origin TEXT DEFAULT '';"
           END-IF
           GOBACK.
       END PROGRAM ADD-ORIGIN.
```
