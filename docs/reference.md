# Every call

```text
CALL "LYN-DB-ONE" USING "SELECT name FROM teas WHERE sku = ?" WS-ARGS WS-ROW
```

Write the values after `USING` in the order of the table. Those in **bold** get the answer, so they must be fields.

- **text**: a string or a `PIC X` field. Spaces at the end don't count.
- **number**: a whole number or a `BINARY-LONG` field.
- `BINARY-LONG` and `BINARY-DOUBLE`: a field declared like that.

`lyncb check` looks at all of it: the name, how many values, and their types.

## Pages

[Guide](pages.md)

| | values | |
|---|---|---|
| `LYN-PARAM-GET` | name, **value** | a part of the address |
| `LYN-PARAM-INT` | name, **number** (`BINARY-LONG`) | the same, as a number |
| `LYN-QUERY-GET` | name, **value** | a value after the `?` |
| `LYN-QUERY-INT` | name, **number** (`BINARY-LONG`) | the same, as a number |
| `LYN-QUERY-DEC` | name, **hundredths** (`BINARY-DOUBLE`) | the same; `12.5` gives 1250 |
| `LYN-PAGE-TITLE` | text | the title of the page |
| `LYN-PAGE-STYLESHEET` | address | a stylesheet |
| `LYN-PAGE-HEAD` | html | HTML in the `<head>`, as it is |
| `LYN-PAGE-PATH` | **path** | the address without its query |
| `LYN-PAGE-REDIRECT` | address | go to another address of this app |
| `LYN-PAGE-NOT-FOUND` |  | answer 404 with the `NotFound` page |

## Components

[Guide](components.md)

| | values | |
|---|---|---|
| `LYN-PROP-GET` | name, **value** | a value from the tag |
| `LYN-PROP-INT` | name, **number** (`BINARY-LONG`) | the same, as a number |

## Server functions and jobs

[Guide](server-functions.md)

| | values | |
|---|---|---|
| `LYN-RPC-ARG-STR` | position, **value** | value 1, 2, ... as text |
| `LYN-RPC-ARG-INT` | position, **number** (`BINARY-LONG`) | as a number |
| `LYN-RPC-ARG-DEC` | position, **hundredths** (`BINARY-DOUBLE`) | `12.5` gives 1250 |
| `LYN-RPC-RETURN-TEXT` | text | answer with text |
| `LYN-RPC-RETURN-JSON` | json | answer with JSON |
| `LYN-RPC-THROW` | message | fail; write `GOBACK` after it |

## Endpoints

[Guide](endpoints.md)

| | values | |
|---|---|---|
| `LYN-BODY-GET` | name, **value** | a field of the form or JSON body; spaces when missing |
| `LYN-RES-JSON` | json | answer with JSON |
| `LYN-RES-JSON-STATUS` | status, json | the same with another status |
| `LYN-RES-TEXT` | status, text | plain text |
| `LYN-RES-CSV` | filename, csv | a download |

## Database

[Guide](database.md)

| | values | |
|---|---|---|
| `LYN-DB-QUERY` | sql, values, **rows** | all rows, as a JSON list |
| `LYN-DB-ONE` | sql, values, **row** | the first row as a JSON object, or spaces |
| `LYN-DB-SCALAR-INT` | sql, values, **number** (`BINARY-DOUBLE`) | the first column of the first row |
| `LYN-DB-EXEC` | sql, values | change something, in one statement; `RETURN-CODE` is how many rows |
| `LYN-DB-EXEC-SCRIPT` | sql | several statements |
| `LYN-DB-LAST-ID` | **number** (`BINARY-DOUBLE`) | the `id` of the last `INSERT` |
| `LYN-CSV-FROM-QUERY` | sql, values, **csv** | rows as CSV |

## JSON

[Guide](json-dates-money.md)

| | values | |
|---|---|---|
| `LYN-JSON-ADD` | **list**, text | add text to a list |
| `LYN-JSON-ADD-INT` | **list**, number (`BINARY-DOUBLE`) | add a number |
| `LYN-JSON-ADD-JSON` | **list**, json | add a list or an object |
| `LYN-JSON-SET` | **object**, key, value | set a key; a value that is a list or object stays one |
| `LYN-JSON-SET-TEXT` | **object**, key, text | set a key to text |
| `LYN-JSON-SET-INT` | **object**, key, number (`BINARY-DOUBLE`) | set a key to a number |
| `LYN-JSON-ARR1` | text, **list** | a list of one text |
| `LYN-JSON-ARR2` | text, text, **list** | a list of two texts |
| `LYN-JSON-FIELD` | object, key, **value** | the value of a key, or spaces |
| `LYN-JSON-INT` | object, key, **number** (`BINARY-DOUBLE`) | the same as a number, or 0 |

## Accounts

[Guide](auth.md)

| | values | |
|---|---|---|
| `LYN-AUTH-USER` | **user**, **signed-in** (`BINARY-LONG`) | the account as JSON, and 1 or 0 |
| `LYN-AUTH-LOGIN` | user | sign this account in: JSON with an `id` |
| `LYN-AUTH-LOGOUT` |  | sign out |
| `LYN-AUTH-END-SESSIONS` | id | sign an account out everywhere |
| `LYN-AUTH-CAN` | permission, **yes** (`BINARY-LONG`) | 1 when the visitor has the permission |
| `LYN-AUTH-HASH` | password, **hash** | a hash to store; `PIC X(256)` |
| `LYN-AUTH-VERIFY` | password, hash, **yes** (`BINARY-LONG`) | 1 when they belong together |
| `LYN-AUTH-DUMMY-VERIFY` | password | takes as long as a real check |
| `LYN-AUTH-NEEDS-REHASH` | hash, **yes** (`BINARY-LONG`) | 1 when the hash is older than today's rules |
| `LYN-SESSION-GET` | key, **value** | from the session, or spaces |
| `LYN-SESSION-SET` | key, text | into the session |
| `LYN-SESSION-DEL` | key | out of the session |
| `LYN-PERM-DEFINE-ROLE` | role, description | a role |
| `LYN-PERM-GRANT-ROLE` | role, permission | gives a role a permission |
| `LYN-PERM-ASSIGN` | id, role | gives an account a role |

## Live values

[Guide](live.md)

| | values | |
|---|---|---|
| `LYN-LIVE-ALLOW` | channel, who | who may listen |
| `LYN-LIVE-EMIT` | channel, value | send to every open page |

## Jobs

[Guide](queue-and-schedule.md)

| | values | |
|---|---|---|
| `LYN-QUEUE-PUSH` | type, values, **number** (`BINARY-DOUBLE`) | a new job, and its number |
| `LYN-QUEUE-STATS` | **stats** | how many wait, run, are done, are dead |
| `LYN-QUEUE-LIST` | **jobs** | the last 30 jobs |
| `LYN-JOB-PROGRESS` | percent, message | how far this job is |
| `LYN-JOB-ID` | **number** (`BINARY-DOUBLE`) | the number of this job; 0 elsewhere |

## Mail, cache, files, validation

[Guide](validation.md)

| | values | |
|---|---|---|
| `LYN-MAIL-SEND` | to, subject, text, **sent** (`BINARY-LONG`) | 1 when it was sent |
| `LYN-CACHE-GET` | key, **value** | spaces when it isn't there |
| `LYN-CACHE-SET` | key, text, seconds | keep it for so long |
| `LYN-STORAGE-PUT` | path, text | write a file; `RETURN-CODE` 0 is good |
| `LYN-STORAGE-GET` | path, **text**, **found** (`BINARY-LONG`) | read a file |
| `LYN-STORAGE-URL` | path, seconds, **address** | a signed address |
| `LYN-VALIDATE` | values, rules, **errors** | spaces when everything is right |

## Dates

[Guide](json-dates-money.md#dates)

| | values | |
|---|---|---|
| `LYN-DATE-TODAY` | **date** | `2026-12-30` |
| `LYN-DATE-MONDAY` | **date** | the Monday of this week |
| `LYN-DATE-ADD-DAYS` | date, days, **date** | also with a negative number |
| `LYN-DATE-NOW` | **seconds** (`BINARY-DOUBLE`) | since 1970 |

## Money

[Guide](json-dates-money.md#money)

| | values | |
|---|---|---|
| `LYN-FMT-MONEY` | cents (`BINARY-DOUBLE`), **text** | 1250 gives `12.50`; `PIC X(32)` |
| `LYN-AMORT-JSON` | number (`BINARY-LONG`), cents (`BINARY-DOUBLE`), rate (`BINARY-LONG`), months (`BINARY-LONG`), fee (`BINARY-LONG`), flat (`BINARY-LONG`), **loan** | a loan as JSON |
| `LYN-AMORT-CALC` | cents (`BINARY-DOUBLE`), rate (`BINARY-LONG`), months (`BINARY-LONG`), fee (`BINARY-LONG`), flat (`BINARY-LONG`), **csv** | the same as text with commas; `PIC X(256)` |
| `LYN-PAYROLL-CALC` | hours (`BINARY-LONG`), limit (`BINARY-LONG`), rate (`BINARY-LONG`), **csv** | a week's pay with overtime at 1.5, all in hundredths; `PIC X(128)` |
| `LYN-ROSTER-PAYROLL` | **json** | the payroll of the roster example, from its tables |

## Others

| | values | |
|---|---|---|
| `LYN-COBOL-VERSION` | **text** | this version; `PIC X(64)` |
| `LYN-HTML-ESCAPE-CHK` | text, length (`BINARY-LONG`), **yes** (`BINARY-LONG`) | 1 when text has `<`, `>`, `&` or quotes; `PIC X(1024)` |
| `LYN-CHECK-CRLF` | text, length (`BINARY-LONG`), **yes** (`BINARY-LONG`) | 1 when text has a line break; `PIC X(1024)` |
| `LYN-CHECK-REDIRECT` | address, length (`BINARY-LONG`), outside (`BINARY-LONG`), **yes** (`BINARY-LONG`) | 1 when the address is safe to go to; `PIC X(512)` |
| `LYN-CHECK-DOTFILE` | path, length (`BINARY-LONG`), **yes** (`BINARY-LONG`) | 1 when the path has a hidden file in it; `PIC X(512)` |

## Annotations

In a `*>` comment of their own, above the program:

| | |
|---|---|
| `@Namespace("Shop.Pages")`, `@Use("Shop.Components")` | above the first program of a file |
| `@Route("/teas/{sku}")`, `@NoLayout` | pages |
| `@Public`, `@Auth`, `@Auth("admin")`, `@Permission("a.b")`, `@RateLimit(10, 60)` | who may, and how often |
| `@Params(id: int, name: string)`, `@Rpc(name)` | server functions |
| `@Endpoint(GET, "/api/teas")` | an endpoint |
| `@Init`, `@Job("type")`, `@Scheduled("0 2 * * *")` | at the start, from the queue, by the clock |
| `@Admin(title="Teas", type="table", group="Shop")` | the [Admin Console](admin.md) |
| `@Service` | listed by `lyncb split:plan` |
