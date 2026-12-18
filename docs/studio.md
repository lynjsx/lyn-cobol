# Studio

`/_lyn/studio` shows how many pages, endpoints, components, functions and scheduled programs an app has. The rest is JSON:

| | |
|---|---|
| `/_lyn/studio/api/overview` | pages, tables, queue, schedule |
| `/_lyn/studio/api/db?table=users` | 100 rows, without password and token columns |
| `/_lyn/studio/api/queue` | jobs |
| `/_lyn/studio/api/profiler` | the last 100 requests, and queries |

It is for development, for a browser on this computer that asks for `localhost` or `127.0.0.1`. It is off in
production, behind a proxy, and for requests from another site.
