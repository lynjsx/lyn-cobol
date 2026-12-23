# Validation

`LYN-VALIDATE` takes the values and the rules as JSON. The third field stays empty when everything is right:

```cobol
*> @Endpoint(POST, "/api/members/check")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-CHECK-MEMBER.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-TEXT            PIC X(200) VALUE SPACES.
       01 WS-DATA            PIC X(1000) VALUE "{}".
       01 WS-ERRORS          PIC X(1000) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-BODY-GET" USING "name" WS-TEXT
           CALL "LYN-JSON-SET-TEXT" USING WS-DATA "name" WS-TEXT
           CALL "LYN-BODY-GET" USING "email" WS-TEXT
           CALL "LYN-JSON-SET-TEXT" USING WS-DATA "email" WS-TEXT
           CALL "LYN-BODY-GET" USING "age" WS-TEXT
           CALL "LYN-JSON-SET-TEXT" USING WS-DATA "age" WS-TEXT
           CALL "LYN-VALIDATE" USING WS-DATA
               '{"name":"required|min:2|max:40","email":"required|email","age":"integer|min:18"}'
               WS-ERRORS
           IF WS-ERRORS = SPACES
               CALL "LYN-RES-JSON" USING '{"ok":true}'
           ELSE
               CALL "LYN-RES-JSON-STATUS" USING 422 WS-ERRORS
           END-IF
           GOBACK.
       END PROGRAM API-CHECK-MEMBER.
```

```json
{"name":["Must be at least 2 characters."],"age":["Must be at least 18."]}
```

| rule | |
|---|---|
| `required` | not empty |
| `min:3`, `max:40` | the length of text, the size of a number, the number of items in a list |
| `email`, `url` | without blanks or line breaks; `url` is for `http` and `https` |
| `numeric`, `integer` | a number, a whole number |
| `in:S,M,L` | one of these |

- Rules other than `required` let an empty value pass.
- With `numeric` or `integer`, `min` and `max` compare the size, also of text like `"17"`.
- A misspelled rule is an error of that field, so nothing passes by accident.

## Errors beside the fields

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. JoinForm.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-EMAIL           PIC X(100) VALUE SPACES IS STATE.
       01 WS-RESULT          PIC X(600) VALUE "{}" IS STATE IS JSON.

       PROCEDURE DIVISION.
           RETURN (
               <form onSubmit={PREVENT-DEFAULT; CALL "joinClub" USING WS-EMAIL GIVING WS-RESULT}>
                   <input type="text" name="email" value={WS-EMAIL} onInput={MOVE EVENT-VALUE TO WS-EMAIL} />
                   {WS-RESULT.email ? <small role="alert">{WS-RESULT.email[0]}</small> : null}
                   <button>Join</button>
                   {WS-RESULT.joined ? <p>Welcome!</p> : null}
               </form>
           ).
       END PROGRAM JoinForm.

*> @Public
*> @RateLimit(10, 60)
*> @Params(email: string)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. joinClub.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-EMAIL           PIC X(100) VALUE SPACES.
       01 WS-DATA            PIC X(200) VALUE "{}".
       01 WS-ERRORS          PIC X(600) VALUE SPACES.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-EMAIL
           CALL "LYN-JSON-SET-TEXT" USING WS-DATA "email" WS-EMAIL
           CALL "LYN-VALIDATE" USING WS-DATA '{"email":"required|email"}' WS-ERRORS
           IF WS-ERRORS = SPACES
               MOVE '{"joined":true}' TO WS-ERRORS
           END-IF
           CALL "LYN-RPC-RETURN-JSON" USING WS-ERRORS
           GOBACK.
       END PROGRAM joinClub.
```
