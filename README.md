# RP6502 BBS Chat

Classic flow:

1. **Log in** with a handle  
2. **Main menu** — pick what to do  
3. **Chat room** — talk, then `/menu` to go back  

## Start server

```bash
cd server
python3 chat_server.py
```

- Browser: http://127.0.0.1:8080/  
- Terminal: `nc <your-lan-ip> 2323`  

## Main menu

| Key | Action |
|-----|--------|
| **C** | Enter chat room |
| **W** | Who is online |
| **H** | Help |
| **G** | Goodbye / hang up |

In chat: type normally. `/menu` returns to the menu. `/quit` hangs up.

## Picocomputer

Run `client/build/chat.rp6502` on **RP6502-RIA-W** (Wi‑Fi required). After dialing, enter your handle, then `C` for chat. The emulator has no modem — use browser/`nc` to test.
