# JSON, dates and money

## Build JSON

Into a `PIC X` field, piece by piece. Quotes in a value stay part of the value:

```cobol
*> @Endpoint(GET, "/api/order-example")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-ORDER-EXAMPLE.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-PACKS           BINARY-DOUBLE VALUE 3.
       01 WS-TAGS            PIC X(100) VALUE "[]".
       01 WS-ORDER           PIC X(400) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-JSON-ADD" USING WS-TAGS "gift"
           CALL "LYN-JSON-ADD-INT" USING WS-TAGS WS-PACKS
           CALL "LYN-JSON-ADD-JSON" USING WS-TAGS '{"fast":true}'
           CALL "LYN-JSON-SET-TEXT" USING WS-ORDER "name" 'Ann "Tea" Lee'
           CALL "LYN-JSON-SET-INT" USING WS-ORDER "packs" WS-PACKS
           CALL "LYN-JSON-SET" USING WS-ORDER "tags" WS-TAGS
           CALL "LYN-RES-JSON" USING WS-ORDER
           GOBACK.
       END PROGRAM API-ORDER-EXAMPLE.
```

```json
{"name":"Ann \"Tea\" Lee","packs":3,"tags":["gift",3,{"fast":true}]}
```

| into a list | into an object | the value |
|---|---|---|
| `LYN-JSON-ADD` | `LYN-JSON-SET-TEXT` | text |
| `LYN-JSON-ADD-INT` | `LYN-JSON-SET-INT` | a whole number, `BINARY-DOUBLE` |
| `LYN-JSON-ADD-JSON` | `LYN-JSON-SET` | a list or object stays one; anything else is text |

Use `LYN-JSON-SET-TEXT` for what a visitor typed: with `LYN-JSON-SET`, `{"a":1}` becomes an object.

Empty a list before using it again: `MOVE "[]" TO WS-TAGS`.

## Read JSON

```cobol
*> @Endpoint(GET, "/api/read-example")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-READ-EXAMPLE.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-ROW             PIC X(100) VALUE '{"name":"Mug","stock":7}'.
       01 WS-NAME            PIC X(40)  VALUE SPACES.
       01 WS-STOCK           BINARY-DOUBLE VALUE 0.
       01 WS-OUT             PIC X(100) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-JSON-FIELD" USING WS-ROW "name" WS-NAME
           CALL "LYN-JSON-INT" USING WS-ROW "stock" WS-STOCK
           ADD 1 TO WS-STOCK
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "was" WS-NAME
           CALL "LYN-JSON-SET-INT" USING WS-OUT "next" WS-STOCK
           CALL "LYN-RES-JSON" USING WS-OUT
           GOBACK.
       END PROGRAM API-READ-EXAMPLE.
```

A missing key gives spaces, or 0. In markup a field with `IS JSON` needs no call: `{WS-ROW.name}`.

## Dates

```cobol
*> @Endpoint(GET, "/api/dates")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-DATES.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-TODAY           PIC X(10)  VALUE SPACES.
       01 WS-MONDAY          PIC X(10)  VALUE SPACES.
       01 WS-DUE             PIC X(10)  VALUE SPACES.
       01 WS-SECONDS         BINARY-DOUBLE VALUE 0.
       01 WS-OUT             PIC X(200) VALUE "{}".

       PROCEDURE DIVISION.
           CALL "LYN-DATE-TODAY" USING WS-TODAY
           CALL "LYN-DATE-MONDAY" USING WS-MONDAY
           CALL "LYN-DATE-ADD-DAYS" USING "2026-12-30" 14 WS-DUE
           CALL "LYN-DATE-NOW" USING WS-SECONDS
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "today" WS-TODAY
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "monday" WS-MONDAY
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "due" WS-DUE
           CALL "LYN-JSON-SET-INT" USING WS-OUT "now" WS-SECONDS
           CALL "LYN-RES-JSON" USING WS-OUT
           GOBACK.
       END PROGRAM API-DATES.
```

Dates are text, `2026-12-30`, in the time zone of the server. So `<`, `>` and `ORDER BY` put them in order.
`LYN-DATE-NOW` gives seconds since 1970.

## Money

Count in cents, or let `COMP-3` keep the decimals. Both are exact:

```cobol
*> src/pages/Invoice.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Invoice.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-PRICE           PIC 9(7)V99 COMP-3 VALUE 12.50.
       01 WS-PACKS           PIC 9(3)   VALUE 3.
       01 WS-TAX             PIC 9(7)V99 COMP-3 VALUE 0.
       01 WS-SUM             PIC 9(7)V99 COMP-3 VALUE 0.
       01 WS-CENTS           BINARY-DOUBLE VALUE 0.
       01 WS-SUM-TEXT        PIC X(32)  VALUE SPACES.

       PROCEDURE DIVISION.
           COMPUTE WS-TAX ROUNDED = WS-PRICE * WS-PACKS * 0.12
           COMPUTE WS-SUM = WS-PRICE * WS-PACKS + WS-TAX
           COMPUTE WS-CENTS = WS-SUM * 100
           CALL "LYN-FMT-MONEY" USING WS-CENTS WS-SUM-TEXT
           RETURN (
               <dl>
                   <dt>Tax</dt><dd>{Fmt.money(WS-TAX, "₱")}</dd>
                   <dt>Total</dt><dd>₱{WS-SUM-TEXT}</dd>
               </dl>
           ).
       END PROGRAM Invoice.
```

`Fmt.money(value, sign)` is for markup; `LYN-FMT-MONEY` takes cents and gives text in the `PROCEDURE DIVISION`.

## A loan

`LYN-AMORT-JSON` works out a loan in fixed-point COBOL. Amounts are in cents, rates in hundredths of a percent:

```cobol
*> @Endpoint(GET, "/api/loan")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-LOAN.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-NUMBER          BINARY-LONG VALUE 1.
       01 WS-AMOUNT          BINARY-DOUBLE VALUE 3000000.
       01 WS-RATE            BINARY-LONG VALUE 1200.
       01 WS-MONTHS          BINARY-LONG VALUE 12.
       01 WS-FEE             BINARY-LONG VALUE 200.
       01 WS-FLAT            BINARY-LONG VALUE 0.
       01 WS-LOAN            PIC X(600) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-AMORT-JSON" USING WS-NUMBER WS-AMOUNT WS-RATE WS-MONTHS WS-FEE WS-FLAT WS-LOAN
           CALL "LYN-RES-JSON" USING WS-LOAN
           GOBACK.
       END PROGRAM API-LOAN.
```

30,000 over 12 months at 12% a year with a fee of 2%: `monthlyPayment` is 2665.46, `netProceeds` 29400.
`WS-FLAT` 1 takes the interest over the whole amount for the whole time.
