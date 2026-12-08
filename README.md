# TCP Chat — Full-Stack Real-Time Chat over Raw TCP Sockets

A real-time group chat built from the networking layer up: a multi-threaded
chat server in **C** on raw POSIX TCP sockets, a **Python** asyncio gateway that
lets browsers reach it over WebSockets, and a **React** frontend, all run with
**Docker Compose**.

| Layer       | Technology                              |
|-------------|-----------------------------------------|
| Core server | C, POSIX sockets, pthreads, Linux       |
| Gateway     | Python 3.12, asyncio, `websockets`      |
| Frontend    | React 18, Vite, served by nginx         |
| Containers  | Docker, Docker Compose                  |

---

## Project demo

<img width="1918" height="885" alt="TCP Chat screenshot 1" src="https://github.com/user-attachments/assets/6e7d2493-3754-4d4b-ba54-c0513ef456fa" />

<img width="1917" height="889" alt="TCP Chat screenshot 2" src="https://github.com/user-attachments/assets/ffadae01-d404-4698-aa66-cb93ca57e3f1" />

---

## System architecture

```mermaid
flowchart LR
    subgraph Host["Your machine / VPS"]
        direction LR
        subgraph Net["Docker Compose network (private)"]
            direction LR
            FE["frontend<br/>nginx :80<br/>static React build"]
            GW["gateway<br/>Python asyncio<br/>:8765"]
            SV["server<br/>C, pthreads<br/>:8080 (internal only)"]
        end
    end

    B1["Browser 1"] -->|"HTTP :3000<br/>(loads the app)"| FE
    B1 <-->|"WebSocket :8765<br/>JSON messages"| GW
    B2["Browser 2"] <-->|"WebSocket :8765"| GW
    GW <-->|"one TCP connection per browser<br/>newline-framed text"| SV
```

The browser first downloads the React app from nginx (port 3000), then opens a
WebSocket to the gateway (port 8765). For every browser, the gateway opens its
own TCP connection to the C server. The C server is **not published** outside
the Docker network; only the gateway can reach it, by the service name `server`.

### Why a gateway?

Browsers cannot open raw TCP sockets; they can only speak web protocols such as
HTTP and WebSocket. The C server speaks plain TCP. The gateway translates:

| Direction          | Browser side (WebSocket)               | Server side (TCP)        |
|--------------------|----------------------------------------|--------------------------|
| Join               | `{"type":"join","name":"alice"}`       | `alice\n`                |
| Browser → server   | `{"type":"chat","text":"hi"}`          | `hi\n`                   |
| Server → browser   | `{"type":"chat","text":"[alice] hi"}`  | `[alice] hi\n`           |

The C server knows nothing about WebSockets; to it, every browser is just
another TCP client.

### Life of one message

```mermaid
sequenceDiagram
    participant A as Alice's browser
    participant G as Gateway
    participant S as C server
    participant B as Bob's browser

    A->>G: WS {"type":"chat","text":"hi"}
    Note over A: shows "hi" locally as "mine"
    G->>S: TCP "hi\n" (Alice's connection)
    Note over S: Alice's thread: read_line() → "hi"<br/>broadcast(): lock, send to all but Alice, unlock
    S->>G: TCP "[alice] hi\n" (Bob's connection)
    G->>B: WS {"type":"chat","text":"[alice] hi"}
```

---

## How the C server works

```
main thread                         one thread per client
───────────                         ─────────────────────
socket → bind → listen              read_line()  → display name
loop:                               broadcast("*** name joined ***")
  accept()  → new client fd         loop:
  full? → "Server full." + close      read_line() → message
  set SO_SNDTIMEO (2 s)               broadcast("[name] message")
  lock → add to registry → unlock   on disconnect:
  pthread_create + pthread_detach     broadcast("*** name left ***")
                                      lock → remove from registry → unlock
                                      close(fd), free
```

- **Shared state.** A fixed array of up to 64 `Client*` slots plus a count,
  protected by a single `pthread_mutex_t`. Every add, remove and broadcast
  holds the lock, so no thread can free a client while another is sending to it.
- **Message framing.** TCP is a byte stream, not a message stream: one `recv()`
  can return half a message or several at once. Messages are terminated by
  `\n`; each client has its own input buffer, and `read_line()` hands out one
  complete line at a time, keeping leftover bytes for the next call.
- **Complete writes.** `send()` may write only part of a buffer; `send_all()`
  loops until every byte is sent.
- **Slow clients.** `broadcast()` sends while holding the lock (so two
  messages never interleave on one socket). If a client stops reading, its
  `send()` would block and stall everyone. Each client socket therefore has a
  2-second send timeout; a client that cannot keep up is shut down and its own
  thread cleans it up, while everyone else carries on.
- **Disconnects.** `recv()` returning 0 means the peer closed. A client is
  removed from the registry *before* its fd is closed, so a reused fd number
  can never receive another client's messages. `SIGPIPE` is ignored (and sends
  use `MSG_NOSIGNAL`) so writing to a closed socket returns an error instead of
  killing the process.

## How the gateway works

One asyncio event loop (a single thread) serves every browser. Per browser it
runs two coroutines side by side, `ws_to_tcp` and `tcp_to_ws`. When either one
finishes (the browser left, or the C server went away), the other is cancelled
and both connections are closed, so neither side is left half-open. Newlines
inside names and messages are replaced with spaces, since a newline would
otherwise split one message into two on the TCP side.

---

## Design decisions and trade-offs

| Decision | Why | Trade-off |
|----------|-----|-----------|
| Thread per client (pthreads) | Simple, blocking code that is easy to follow | ~1 thread and stack per user; doesn't scale to thousands of connections (`epoll` would) |
| One global mutex | Easy to reason about; no deadlock possible with one lock | All broadcasts are serialized |
| Send while holding the lock, with a send timeout | Clients can't be freed mid-send; messages never interleave | A stuck client can delay a broadcast by up to 2 s before it's dropped |
| Newline-delimited text protocol | Trivial to parse and debug (works with `nc`) | Messages can't contain newlines |
| Separate gateway instead of WebSocket in C | Keeps the C server a pure TCP server; WebSocket handshake and framing handled by a mature library | One extra hop and one extra TCP connection per user |
| asyncio in the gateway | The gateway mostly waits on I/O; one event loop handles many connections cheaply | CPU-heavy work would block the loop (there is none here) |

## Limitations and next steps

- Replace thread-per-client with an `epoll` event loop for many thousands of connections.
- Give each client an outgoing queue so a slow reader never holds the lock.
- No authentication; display names are not unique.
- Plain `ws://`; use `wss://` (TLS) behind a reverse proxy in production.
- No message history or rooms; messages exist only while they are being delivered.

---

## Run locally (Docker, recommended)

```bash
git clone https://github.com/nidhiii128/tcp-chat-server.git
cd tcp-chat-server
docker compose up --build
```

Open http://localhost:3000 in two or more browser tabs and start chatting.

## Run locally (without Docker)

**1. C server**
```bash
cd server
make
./server 8080
```

**2. Python gateway** (new terminal)
```bash
cd gateway
pip install -r requirements.txt
CHAT_SERVER_HOST=localhost CHAT_SERVER_PORT=8080 python gateway.py
```

**3. React dev server** (new terminal)
```bash
cd frontend
npm install
npm run dev
```

Open http://localhost:5173.

**Talk to the C server directly.** Because the protocol is plain text, you can
join from a terminal while the server runs (first line is your name):
```bash
nc localhost 8080
```

## Deploy to a Linux server

```bash
curl -fsSL https://get.docker.com | sh        # install Docker
git clone https://github.com/nidhiii128/tcp-chat-server.git
cd tcp-chat-server
docker compose up -d --build
```

The frontend connects to port 8765 on whatever host served the page, so no
configuration change is needed. Open ports 3000 (HTTP) and 8765 (WebSocket)
in the firewall, e.g. `ufw allow 3000 && ufw allow 8765`. The app is then at
`http://YOUR_SERVER_IP:3000`. To point the frontend at a different gateway,
set the `VITE_WS_URL` build arg in `docker-compose.yml`.

---

## Project structure

```
.
├── server/
│   ├── server.c          TCP server: socket lifecycle, framing, threads, broadcast
│   ├── Makefile
│   └── Dockerfile
├── gateway/
│   ├── gateway.py        WebSocket ↔ TCP bridge (asyncio)
│   ├── requirements.txt
│   └── Dockerfile
├── frontend/
│   ├── src/
│   │   ├── App.jsx       Join screen and chat UI
│   │   ├── main.jsx
│   │   └── index.css
│   ├── index.html
│   ├── nginx.conf
│   ├── package.json
│   ├── vite.config.js
│   └── Dockerfile        Multi-stage: Vite build → nginx
├── docker-compose.yml
└── README.md
```
