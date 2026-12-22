# Mail

```cobol
*> @Job("welcome_mail")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. WELCOME-MAIL.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-TO              PIC X(100) VALUE SPACES.
       01 WS-NAME            PIC X(40)  VALUE SPACES.
       01 WS-BODY            PIC X(500) VALUE SPACES.
       01 WS-SENT            BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-TO
           CALL "LYN-RPC-ARG-STR" USING 2 WS-NAME
           STRING "Hello " FUNCTION TRIM(WS-NAME) "," X"0A" X"0A" "Glad you're here."
               DELIMITED BY SIZE INTO WS-BODY
           CALL "LYN-MAIL-SEND" USING WS-TO "Welcome" WS-BODY WS-SENT
           IF WS-SENT = 0
               CALL "LYN-RPC-THROW" USING "The mail wasn't sent"
           END-IF
           GOBACK.
       END PROGRAM WELCOME-MAIL.

*> @Endpoint(POST, "/api/welcome")
*> @RateLimit(5, 300)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-WELCOME.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-EMAIL           PIC X(100) VALUE SPACES.
       01 WS-VALUES          PIC X(200) VALUE SPACES.
       01 WS-JOB             BINARY-DOUBLE VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-BODY-GET" USING "email" WS-EMAIL
           CALL "LYN-JSON-ARR2" USING WS-EMAIL "Ann" WS-VALUES
           CALL "LYN-QUEUE-PUSH" USING "welcome_mail" WS-VALUES WS-JOB
           CALL "LYN-RES-JSON" USING '{"ok":true}'
           GOBACK.
       END PROGRAM API-WELCOME.
```

In a job a mail that fails is tried again, and no visitor waits for the mail server.

## Where it goes

| `MAIL_DRIVER` | |
|---|---|
| `log` | the file `.lyn-cache/mail.log`; the default in development |
| `smtp` | a relay |
| `none` | nowhere, and `WS-SENT` is 0; the default in production |

```ini
MAIL_DRIVER=smtp
MAIL_FROM=shop@example.com
SMTP_HOST=127.0.0.1
SMTP_PORT=25
```

There is no TLS and no sign-in to the mail server. Use a relay on this computer or network, such as Postfix, that sends
it on.

Mails are plain text. An address or subject with a line break in it is refused.
