# Signing in and permissions

## The table

Name it in `lyn.json`, so that every request looks the account up again:

```json
{ "name": "Club", "database": "database/app.sqlite", "auth": { "table": "users" } }
```

```cobol
*> ui/Users.lyncb
*> @Init
       IDENTIFICATION DIVISION.
       PROGRAM-ID. CLUB-USERS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-COUNT           BINARY-DOUBLE VALUE 0.
       01 WS-HASH            PIC X(256) VALUE SPACES.
       01 WS-ARGS            PIC X(300) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-DB-EXEC-SCRIPT" USING
               "CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, email TEXT UNIQUE NOT NULL, name TEXT NOT NULL, role TEXT NOT NULL, password_hash TEXT NOT NULL);"
           CALL "LYN-DB-SCALAR-INT" USING "SELECT COUNT(*) FROM users" "[]" WS-COUNT
           IF WS-COUNT = 0
*> For trying out. Choose another password before anybody else can reach the app
               CALL "LYN-AUTH-HASH" USING "correct horse" WS-HASH
               CALL "LYN-JSON-ADD" USING WS-ARGS WS-HASH
               CALL "LYN-DB-EXEC" USING
                   "INSERT INTO users (email, name, role, password_hash) VALUES ('ann@example.com', 'Ann', 'staff', ?)" WS-ARGS
           END-IF
           GOBACK.
       END PROGRAM CLUB-USERS.
```

## The sign-in page

```cobol
*> ui/pages/Login.lyncb
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Login.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-EMAIL           PIC X(100) VALUE SPACES IS STATE.
       01 WS-PASSWORD        PIC X(128) VALUE SPACES IS STATE.
       01 WS-ERROR           PIC X(100) VALUE SPACES IS STATE.

       PROCEDURE DIVISION.
           CALL "LYN-PAGE-TITLE" USING "Sign in"
           RETURN (
               <form onSubmit={PREVENT-DEFAULT;
                               CALL "signIn" USING WS-EMAIL WS-PASSWORD
                                   ON EXCEPTION MOVE EVENT-ERROR TO WS-ERROR
                                   NOT ON EXCEPTION NAVIGATE "/me"
                               END-CALL}>
                   <input type="email" autocomplete="username" required value={WS-EMAIL} onInput={MOVE EVENT-VALUE TO WS-EMAIL} />
                   <input type="password" autocomplete="current-password" required value={WS-PASSWORD} onInput={MOVE EVENT-VALUE TO WS-PASSWORD} />
                   <button>Sign in</button>
                   {WS-ERROR != "" ? <p role="alert">{WS-ERROR}</p> : null}
               </form>
           ).
       END PROGRAM Login.

*> @Public
*> @RateLimit(5, 300)
*> @Params(email: string, password: string)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. signIn.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-EMAIL           PIC X(100) VALUE SPACES.
       01 WS-PASSWORD        PIC X(128) VALUE SPACES.
       01 WS-ARGS            PIC X(200) VALUE "[]".
       01 WS-ROW             PIC X(800) VALUE SPACES.
       01 WS-HASH            PIC X(256) VALUE SPACES.
       01 WS-OK              BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-EMAIL
           CALL "LYN-RPC-ARG-STR" USING 2 WS-PASSWORD
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-EMAIL
           CALL "LYN-DB-ONE" USING "SELECT password_hash FROM users WHERE email = ?" WS-ARGS WS-ROW
           IF WS-ROW = SPACES
*> As slow as a real check, so that the time doesn't tell which accounts exist
               CALL "LYN-AUTH-DUMMY-VERIFY" USING WS-PASSWORD
           ELSE
               CALL "LYN-JSON-FIELD" USING WS-ROW "password_hash" WS-HASH
               CALL "LYN-AUTH-VERIFY" USING WS-PASSWORD WS-HASH WS-OK
           END-IF
           IF WS-OK = 0
               CALL "LYN-RPC-THROW" USING "Wrong email or password"
               GOBACK
           END-IF
           CALL "LYN-DB-ONE" USING "SELECT id, name, role FROM users WHERE email = ?" WS-ARGS WS-ROW
           CALL "LYN-AUTH-LOGIN" USING WS-ROW
           CALL "LYN-RPC-RETURN-TEXT" USING "Welcome"
           GOBACK.
       END PROGRAM signIn.
```

`LYN-AUTH-LOGIN` trusts what it gets: check the password first.

## Who is it?

```cobol
*> ui/pages/Me.lyncb
*> @Auth
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Me.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-USER            PIC X(800) VALUE "{}" IS JSON.
       01 WS-SIGNED-IN       BINARY-LONG VALUE 0.
       01 WS-MAY-REPORT      BINARY-LONG VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-AUTH-USER" USING WS-USER WS-SIGNED-IN
           CALL "LYN-AUTH-CAN" USING "reports.make" WS-MAY-REPORT
           RETURN (
               <main>
                   <h1>Hello, {WS-USER.name}</h1>
                   {WS-MAY-REPORT = 1 ? <a href="/reports">Reports</a> : null}
                   <button onClick={CALL "signOut" NOT ON EXCEPTION NAVIGATE "/login" END-CALL}>Sign out</button>
               </main>
           ).
       END PROGRAM Me.

*> @Public
       IDENTIFICATION DIVISION.
       PROGRAM-ID. signOut.

       PROCEDURE DIVISION.
           CALL "LYN-AUTH-LOGOUT"
           CALL "LYN-RPC-RETURN-TEXT" USING "Bye"
           GOBACK.
       END PROGRAM signOut.
```

`LYN-AUTH-USER` gives what `LYN-AUTH-LOGIN` got, without password columns. On a page without `@Auth`, look at the
second field first: 0 is a guest.

## Roles and permissions

`@Auth("staff")` compares the account's `role`. Permissions are finer; roles have them, and accounts have roles:

```cobol
*> @Init
       IDENTIFICATION DIVISION.
       PROGRAM-ID. CLUB-ROLES.

       PROCEDURE DIVISION.
           CALL "LYN-PERM-DEFINE-ROLE" USING "staff" "Works here"
           CALL "LYN-PERM-GRANT-ROLE" USING "staff" "reports.make"
           CALL "LYN-PERM-GRANT-ROLE" USING "staff" "members.*"
           CALL "LYN-PERM-ASSIGN" USING "1" "staff"
           GOBACK.
       END PROGRAM CLUB-ROLES.

*> @Permission("reports.make")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. Reports.

       PROCEDURE DIVISION.
           RETURN (
               <main>
                   <h1>Reports</h1>
                   <button permission="members.remove" onClick={CALL "removeMember" USING 7}>Remove member 7</button>
               </main>
           ).
       END PROGRAM Reports.

*> @Permission("members.remove")
*> @Params(id: int)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. removeMember.

       PROCEDURE DIVISION.
           CALL "LYN-RPC-RETURN-TEXT" USING "Removed"
           GOBACK.
       END PROGRAM removeMember.
```

- `members.*` is every permission that starts with `members.`, and `*` is all of them.
- The first value of `LYN-PERM-ASSIGN` is the account's `id`, as text.
- While the tables with the permissions can't be read nobody has any: the server's log says why.
- `permission="..."` on a tag leaves it out of the page. The function still needs its own guard.

## A new password

```cobol
*> @Auth
*> @RateLimit(5, 300)
*> @Params(password: string)
       IDENTIFICATION DIVISION.
       PROGRAM-ID. changePassword.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-PASSWORD        PIC X(128) VALUE SPACES.
       01 WS-HASH            PIC X(256) VALUE SPACES.
       01 WS-USER            PIC X(800) VALUE SPACES.
       01 WS-ID              PIC X(20)  VALUE SPACES.
       01 WS-SIGNED-IN       BINARY-LONG VALUE 0.
       01 WS-ARGS            PIC X(400) VALUE "[]".

       PROCEDURE DIVISION.
           CALL "LYN-RPC-ARG-STR" USING 1 WS-PASSWORD
           IF FUNCTION LENGTH(FUNCTION TRIM(WS-PASSWORD)) < 12
               CALL "LYN-RPC-THROW" USING "At least 12 characters, please"
               GOBACK
           END-IF
           CALL "LYN-AUTH-USER" USING WS-USER WS-SIGNED-IN
           CALL "LYN-JSON-FIELD" USING WS-USER "id" WS-ID
           CALL "LYN-AUTH-HASH" USING WS-PASSWORD WS-HASH
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-HASH
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-ID
           CALL "LYN-DB-EXEC" USING "UPDATE users SET password_hash = ? WHERE id = ?" WS-ARGS
           CALL "LYN-AUTH-END-SESSIONS" USING WS-ID
           CALL "LYN-RPC-RETURN-TEXT" USING "Changed. Sign in again"
           GOBACK.
       END PROGRAM changePassword.
```

`LYN-AUTH-END-SESSIONS` signs the account out on every device.

Hashes made with fewer rounds than today's still work. After a good sign-in, `LYN-AUTH-NEEDS-REHASH` says whether to
store a new one:

```text
CALL "LYN-AUTH-NEEDS-REHASH" USING WS-HASH WS-OLD
IF WS-OLD = 1
    CALL "LYN-AUTH-HASH" USING WS-PASSWORD WS-HASH
    ...UPDATE users
END-IF
```

## The session

Small things about one visitor, also without an account:

```cobol
*> @Endpoint(GET, "/api/visits")
       IDENTIFICATION DIVISION.
       PROGRAM-ID. API-VISITS.

       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01 WS-TEXT            PIC X(9)   VALUE SPACES.
       01 WS-VISITS          PIC 9(9)   VALUE 0.

       PROCEDURE DIVISION.
           CALL "LYN-SESSION-GET" USING "visits" WS-TEXT
           IF WS-TEXT NOT = SPACES
               MOVE WS-TEXT TO WS-VISITS
           END-IF
           ADD 1 TO WS-VISITS
           MOVE WS-VISITS TO WS-TEXT
           IF WS-VISITS > 3
               CALL "LYN-SESSION-DEL" USING "visits"
           ELSE
               CALL "LYN-SESSION-SET" USING "visits" WS-TEXT
           END-IF
           CALL "LYN-RES-TEXT" USING 200 WS-TEXT
           GOBACK.
       END PROGRAM API-VISITS.
```

Sessions are in the database. The cookie holds a signed, random number only. They end after 12 hours without a visit,
or after 7 days. `"sessionCookie": "club_session"` in `lyn.json` gives the cookie another name: needed when two apps
run on one host.

## Not included

Sign-in with Google or GitHub, second factors and password mails have no calls yet.
