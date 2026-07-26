#!/usr/bin/env python3
"""
RP6502 Chat — BBS-style login + main menu + one chat room

  Web  http://127.0.0.1:8080/
  TCP  nc <lan-ip> 2323
"""

from __future__ import annotations

import argparse
import asyncio
import json
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Awaitable, Callable, Optional

STATIC = Path(__file__).parent / "static"
NICK_RE = re.compile(r"^[A-Za-z0-9_-]{1,16}$")
GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

BANNER = """\
========================================
         R P 6 5 0 2   B B S
         one room - many faces
========================================
"""

MENU = """\
--- MAIN MENU ---
  [C] Chat room
  [W] Who is online
  [H] Help
  [G] Goodbye

Command: """

# ANSI clear screen + cursor home (terminals / nc)
ANSI_CLEAR = "\x1b[2J\x1b[H"


@dataclass
class Client:
    name: str
    kind: str  # web | tcp
    state: str = "menu"  # menu | chat
    writer: Optional[asyncio.StreamWriter] = None
    ws_send: Optional[Callable[[str], Awaitable[None]]] = None


class Board:
    def __init__(self) -> None:
        self.clients: dict[str, Client] = {}
        self.lock = asyncio.Lock()

    async def send(self, client: Client, line: str) -> bool:
        # Allow multi-line payloads; normalize to CRLF for TCP
        text = line.replace("\r\n", "\n").replace("\r", "\n")
        try:
            if client.writer is not None:
                payload = text.replace("\n", "\r\n")
                if not payload.endswith("\r\n"):
                    payload += "\r\n"
                client.writer.write(payload.encode("ascii", "replace"))
                await client.writer.drain()
            elif client.ws_send is not None:
                # Web gets one WS message per logical line
                for part in text.split("\n"):
                    await client.ws_send(part)
            return True
        except Exception:
            return False

    async def broadcast_chat(self, line: str) -> None:
        async with self.lock:
            targets = [c for c in self.clients.values() if c.state == "chat"]
        dead: list[Client] = []
        for c in targets:
            if not await self.send(c, line):
                dead.append(c)
        for c in dead:
            await self.logout(c)

    async def login(self, client: Client) -> Optional[str]:
        if not NICK_RE.match(client.name):
            return "Handle must be 1-16 chars: A-Z a-z 0-9 _ -"
        key = client.name.lower()
        async with self.lock:
            if key in self.clients:
                return "That handle is already online"
            self.clients[key] = client
        return None

    async def logout(self, client: Client) -> None:
        was_chat = client.state == "chat"
        async with self.lock:
            key = client.name.lower()
            if self.clients.get(key) is not client:
                return
            del self.clients[key]
        if was_chat:
            await self.broadcast_chat(f"* {client.name} left the chat")

    def who_line(self) -> str:
        people = sorted(self.clients.values(), key=lambda c: c.name.lower())
        if not people:
            return "* Nobody online."
        bits = [f"{c.name}({'chat' if c.state == 'chat' else 'menu'})" for c in people]
        return "* Online: " + ", ".join(bits)


BOARD = Board()


async def show_menu(client: Client, *, clear: bool = True) -> None:
    client.state = "menu"
    if clear:
        if client.kind == "web":
            await BOARD.send(client, "OK CLEAR")
        elif client.writer is not None:
            try:
                client.writer.write(ANSI_CLEAR.encode("ascii"))
                await client.writer.drain()
            except Exception:
                pass
    await BOARD.send(client, MENU.rstrip("\n"))


async def enter_chat(client: Client) -> None:
    client.state = "chat"
    await BOARD.send(client, f"* Entering chat as {client.name}. /menu returns to menu.")
    await BOARD.broadcast_chat(f"* {client.name} entered chat")
    await BOARD.send(client, BOARD.who_line())


async def handle_menu(client: Client, line: str) -> bool:
    """Return False to disconnect."""
    cmd = line.strip().lower()
    if not cmd:
        await show_menu(client, clear=False)
        return True
    if cmd in ("g", "q", "quit", "goodbye", "logoff"):
        await BOARD.send(client, "Thanks for calling. NO CARRIER")
        return False
    if cmd in ("c", "chat"):
        await enter_chat(client)
        return True
    if cmd in ("w", "who"):
        await BOARD.send(client, BOARD.who_line())
        await show_menu(client, clear=False)
        return True
    if cmd in ("h", "help", "?"):
        await BOARD.send(
            client,
            "This is a tiny BBS.\n"
            "  C — talk in the shared chat room\n"
            "  W — see who is connected\n"
            "  G — hang up\n"
            "In chat: type normally, /menu for this menu, /quit to hang up.",
        )
        await show_menu(client, clear=False)
        return True
    await BOARD.send(client, "Unknown. Try C, W, H, or G.")
    await show_menu(client, clear=False)
    return True


async def handle_chat(client: Client, line: str) -> bool:
    """Return False to disconnect."""
    if line.startswith("/"):
        cmd = line.split()[0].lower()
        if cmd in ("/menu", "/q"):
            await BOARD.broadcast_chat(f"* {client.name} returned to the menu")
            await show_menu(client)
            return True
        if cmd in ("/quit", "/exit", "/logoff"):
            await BOARD.send(client, "Thanks for calling. NO CARRIER")
            return False
        if cmd == "/who":
            await BOARD.send(client, BOARD.who_line())
            return True
        if cmd == "/help":
            await BOARD.send(client, "Chat: type to talk. /menu /who /quit")
            return True
        await BOARD.send(client, "Unknown. /menu /who /quit")
        return True

    msg = line.strip()[:200]
    if msg:
        await BOARD.broadcast_chat(f"{client.name}: {msg}")
    return True


async def handle_input(client: Client, line: str) -> bool:
    if client.state == "chat":
        return await handle_chat(client, line)
    return await handle_menu(client, line)


async def read_line(reader: asyncio.StreamReader, timeout: float = 600.0) -> Optional[str]:
    try:
        raw = await asyncio.wait_for(reader.readline(), timeout=timeout)
    except asyncio.TimeoutError:
        return None
    if not raw:
        return None
    return raw.decode("ascii", "replace").rstrip("\r\n")


async def handle_tcp(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    writer.write((BANNER + "\r\nEnter your handle to log in.\r\nHandle: ").encode())
    await writer.drain()

    nick = await read_line(reader, 180.0)
    if not nick:
        writer.close()
        await writer.wait_closed()
        return

    client = Client(name=nick, kind="tcp", writer=writer)
    err = await BOARD.login(client)
    if err:
        writer.write(f"ERROR: {err}\r\n".encode())
        await writer.drain()
        writer.close()
        await writer.wait_closed()
        return

    await BOARD.send(client, f"Welcome, {client.name}.")
    await show_menu(client)

    try:
        while True:
            line = await read_line(reader)
            if line is None:
                break
            if not await handle_input(client, line):
                break
            if client.name.lower() not in BOARD.clients:
                break
    finally:
        if client.name.lower() in BOARD.clients:
            await BOARD.logout(client)
        try:
            writer.close()
            await writer.wait_closed()
        except Exception:
            pass


def ws_accept_key(key: str) -> str:
    import base64
    import hashlib

    return base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()


async def ws_send_text(writer: asyncio.StreamWriter, text: str) -> None:
    data = text.encode("utf-8")
    header = bytearray([0x81])
    n = len(data)
    if n < 126:
        header.append(n)
    elif n < 65536:
        header.append(126)
        header.extend(n.to_bytes(2, "big"))
    else:
        header.append(127)
        header.extend(n.to_bytes(8, "big"))
    writer.write(header + data)
    await writer.drain()


async def ws_recv_text(reader: asyncio.StreamReader) -> Optional[str]:
    hdr = await reader.readexactly(2)
    opcode = hdr[0] & 0x0F
    masked = (hdr[1] & 0x80) != 0
    length = hdr[1] & 0x7F
    if length == 126:
        length = int.from_bytes(await reader.readexactly(2), "big")
    elif length == 127:
        length = int.from_bytes(await reader.readexactly(8), "big")
    mask = await reader.readexactly(4) if masked else b""
    payload = bytearray(await reader.readexactly(length))
    if masked:
        for i in range(len(payload)):
            payload[i] ^= mask[i % 4]
    if opcode == 0x8:
        return None
    if opcode != 0x1:
        return ""
    return payload.decode("utf-8", "replace")


async def handle_ws(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    client: Optional[Client] = None
    try:
        await ws_send_text(writer, BANNER.strip())
        await ws_send_text(writer, "Enter your handle to log in.")
        while True:
            msg = await ws_recv_text(reader)
            if msg is None:
                break
            if not msg:
                continue
            try:
                data = json.loads(msg)
            except json.JSONDecodeError:
                if client is None:
                    await ws_send_text(writer, "ERROR: login first")
                    continue
                if not await handle_input(client, msg.strip()):
                    break
                continue

            cmd = data.get("cmd")
            if cmd == "login":
                client = Client(
                    name=str(data.get("nick", "")).strip(),
                    kind="web",
                    ws_send=lambda t, w=writer: ws_send_text(w, t),
                )
                err = await BOARD.login(client)
                if err:
                    await ws_send_text(writer, f"ERROR: {err}")
                    client = None
                    continue
                await ws_send_text(writer, f"Welcome, {client.name}.")
                await ws_send_text(writer, "OK MENU")
                await show_menu(client)
            elif cmd == "chat" and client is not None:
                if not await handle_input(client, str(data.get("text", "")).strip()):
                    break
                if client.name.lower() not in BOARD.clients:
                    break
            elif cmd == "quit":
                break
    finally:
        if client is not None and client.name.lower() in BOARD.clients:
            await BOARD.logout(client)
        try:
            writer.close()
            await writer.wait_closed()
        except Exception:
            pass


async def handle_http(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    try:
        req = await asyncio.wait_for(reader.readline(), timeout=30.0)
    except (asyncio.TimeoutError, asyncio.IncompleteReadError):
        writer.close()
        return
    if not req:
        writer.close()
        return

    request_line = req.decode("latin1", "replace").strip()
    headers: dict[str, str] = {}
    while True:
        line = await reader.readline()
        if line in (b"\r\n", b"\n", b""):
            break
        k, _, v = line.decode("latin1", "replace").partition(":")
        headers[k.strip().lower()] = v.strip()

    parts = request_line.split()
    method = parts[0] if parts else "GET"
    path = parts[1].split("?", 1)[0] if len(parts) > 1 else "/"

    if (
        path.startswith("/ws")
        and headers.get("upgrade", "").lower() == "websocket"
        and "sec-websocket-key" in headers
    ):
        accept = ws_accept_key(headers["sec-websocket-key"])
        writer.write(
            (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            ).encode()
        )
        await writer.drain()
        await handle_ws(reader, writer)
        return

    if method == "GET" and path in ("/", "/index.html"):
        body = (STATIC / "index.html").read_bytes()
        writer.write(
            (
                f"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n"
            ).encode()
            + body
        )
    else:
        writer.write(b"HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n")
    await writer.drain()
    writer.close()


async def main_async(host: str, http_port: int, tcp_port: int) -> None:
    tcp = await asyncio.start_server(handle_tcp, host, tcp_port)
    http = await asyncio.start_server(handle_http, host, http_port)
    print(f"BBS web:  http://127.0.0.1:{http_port}/")
    print(f"BBS TCP:  nc <your-lan-ip> {tcp_port}")
    print("Flow: login handle → main menu → [C] chat")
    async with tcp, http:
        await asyncio.gather(tcp.serve_forever(), http.serve_forever())


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="0.0.0.0")
    p.add_argument("--http-port", type=int, default=8080)
    p.add_argument("--tcp-port", type=int, default=2323)
    args = p.parse_args()
    try:
        asyncio.run(main_async(args.host, args.http_port, args.tcp_port))
    except KeyboardInterrupt:
        print("\nNO CARRIER")


if __name__ == "__main__":
    main()
