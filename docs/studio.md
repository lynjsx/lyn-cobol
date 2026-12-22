# Studio

`/_lyn/studio` has three tabs. **Overview** shows how many pages, endpoints, components, functions and scheduled
programs an app has, **Routes** lists the addresses with their pages, and **Components** draws the component graph.
The rest is JSON:

| | |
|---|---|
| `/_lyn/studio/api/overview` | pages, tables, queue, schedule |
| `/_lyn/studio/api/graph` | the component graph |
| `/_lyn/studio/api/db?table=users` | 100 rows, without password and token columns |
| `/_lyn/studio/api/queue` | jobs |
| `/_lyn/studio/api/profiler` | the last 100 requests, and queries |

It is for development, and only for you: a browser on this computer that asks for `localhost`, a name that ends in
`.localhost`, or `127.0.0.1`. It is off in production, for requests from another site, and for visitors who come
[through a tunnel or proxy](security.md#in-development).

## Components: the component graph

Studio reads the `.lyncb` files as they are now, with the same compiler as `lyncb check` (cobc doesn't run), so the
graph is there also while the app has mistakes.

- Every program with markup is a box: pages (with their address), the layout (`src/pages/Layout.lyncb`) and
  components, in columns from the pages to what they draw. `NotFound` is a page without an address.
- **Renders**: an arrow from a component to each component tag in its markup, also inside `{...}`, in `.map(...)`
  and in attribute values, labelled with the attributes it gives (`title, level, children`). The layout's dashed
  arrow points to the pages it is around; a page with `*> @NoLayout` has none.
- **Props**: what a component reads from its tag, `CALL "LYN-PROP-GET" USING "title" WS-TITLE` or
  `CALL "LYN-PROP-INT" USING "level" WS-LEVEL`, with the field's type (`PIC X(60)`, `BINARY-LONG`) and its `VALUE`
  as the default. No prop is required: what the tag doesn't give leaves the field at its `VALUE`.
- **Contexts**: every `IS CONTEXT "key"` is a round box. An orange arrow goes from each component that changes the
  field (an event such as `onClick={ADD 1 TO WS-PACKS}`, a `MOVE`, `COMPUTE`, `ADD ... TO` and the like in its
  PROCEDURE DIVISION, or a `CALL` that gets the field back), a dotted one to each component that only reads it.
  The default is the `VALUE` of the first component that declares it. COBOL has no context on the server: the
  values of one request are in fields, and the session is in `LYN-SESSION-GET`.
- Click a box for its details: the props with their types and defaults, what it draws and with which attributes,
  who draws it, the layout around it, and its contexts. Clicking a context lists who writes and who reads it.
- The list on the left filters by name, address or file; scroll to zoom and drag to move. Components that nothing
  draws, and files that can't be read, are listed when nothing is selected.

`GET /_lyn/studio/api/graph` answers the same data as JSON. An `id` is the name with the file's
`*> @Namespace`, so `Site.Pages.Products.Product`; a tag that names no component has `component: null`.

```
{ components: [{ id, name, file, line, kind: "page" | "layout" | "component", route, layouts: [id],
                 props: [{ name, type, required, default }],
                 renders: [{ component, tag, props: [name], line }],
                 contexts: [{ id: "client:cart", key, kind: "client", access: "read" | "write", variable: "WS-CART" }] }],
  contexts: [{ id, key, kind, default, readers: [id], writers: [id] }],
  problems: [{ file, line, message }] }
```

Every Lyn port answers it in this shape and draws it with the same view.
