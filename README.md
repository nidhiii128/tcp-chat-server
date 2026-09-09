# TCP Chat — Full Stack Real-time Chat App

A real-time chat application built from the networking layer up.

```
Browser (React)
     ↕  WebSocket
Python Gateway        ← protocol bridge: WebSocket ↔ raw TCP
     ↕  raw TCP
C Chat Server         ← networking core: POSIX sockets + pthreads
```

The C server handles all chat logic over raw TCP. The Python gateway translates
WebSocket frames from browsers into TCP streams the C server understands.
The React frontend is served by nginx and connects to the gateway.

---

## Stack

| Layer       | Technology                          |
|-------------|-------------------------------------|
| Core server | C, POSIX sockets, pthreads, Linux   |
| Gateway     | Python 3.12, asyncio, websockets    |
| Frontend    | React 18, Vite                      |
| Serving     | nginx                               |
| Containers  | Docker, Docker Compose              |

---

## Run locally (Docker)

```bash
git clone https://github.com/nidhiii128/tcp-chat-server.git
cd tcp-chat-app

docker compose up --build
```

Open http://localhost:3000 in multiple browser tabs and start chatting.

---

## Run locally (without Docker)

**1. Build and start the C server**
```bash
cd server
make
./server 8080
```

**2. Start the Python gateway** (in a new terminal)
```bash
cd gateway
pip install -r requirements.txt
CHAT_SERVER_HOST=localhost CHAT_SERVER_PORT=8080 python gateway.py
```

**3. Start the React dev server** (in a new terminal)
```bash
cd frontend
npm install
VITE_WS_URL=ws://localhost:8765 npm run dev
```

Open http://localhost:5173

---

## Deploy to a Linux VPS (DigitalOcean / Hetzner / any Ubuntu server)

**1. SSH into your server and install Docker**
```bash
curl -fsSL https://get.docker.com | sh
```

**2. Clone the repo**
```bash
git clone https://github.com/<you>/tcp-chat-app.git
cd tcp-chat-app
```

**3. Edit docker-compose.yml — set your server's public IP**

Change the `VITE_WS_URL` build arg:
```yaml
args:
  VITE_WS_URL: "ws://YOUR_SERVER_IP:8765"
```

**4. Start**
```bash
docker compose up -d --build
```

Your app will be live at `http://YOUR_SERVER_IP:3000`.

Open ports 3000 (HTTP) and 8765 (WebSocket) in your firewall:
```bash
ufw allow 3000
ufw allow 8765
```

---

## Project structure

```
tcp-chat-app/
├── server/
│   ├── server.c          TCP server — socket lifecycle, threading, broadcast
│   ├── Makefile
│   └── Dockerfile
├── gateway/
│   ├── gateway.py        WebSocket ↔ TCP bridge (asyncio)
│   ├── requirements.txt
│   └── Dockerfile
├── frontend/
│   ├── src/
│   │   ├── App.jsx       Join screen + chat UI
│   │   └── index.css
│   ├── nginx.conf
│   ├── package.json
│   ├── vite.config.js
│   └── Dockerfile        Multi-stage: Vite build → nginx
├── docker-compose.yml
└── .gitignore
```

## Project Demo

<img width="1918" height="885" alt="image" src="https://github.com/user-attachments/assets/6e7d2493-3754-4d4b-ba54-c0513ef456fa" />

<img width="1917" height="889" alt="image" src="https://github.com/user-attachments/assets/ffadae01-d404-4698-aa66-cb93ca57e3f1" />
