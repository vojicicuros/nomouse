# KeyMouse

Use your keyboard as a mouse on Windows. Single native executable, no dependencies, no input lag (low-level hook + `SendInput`).

## Quick start

Run `keymouse.exe`. A gray dot appears in the system tray. Press **CapsLock** — the dot turns green and a **MOUSE** badge appears in the top-right corner. You're driving the cursor now.

## Keys (while in mouse mode)

| Key | Action |
|---|---|
| **CapsLock** | Toggle mouse mode on/off |
| **Esc** | Exit mouse mode |
| **I / J / K / L** | Move cursor up / left / down / right (hold two for diagonals) |
| **F** or **Space** | Left click — *hold to drag & drop* |
| **;** | Right click |
| **D** | Middle click |
| **U / O** | Scroll down / up |
| **M / .** | Scroll left / right |
| **G** | Center cursor on current monitor |
| **Shift** (hold) | Fast movement / fast scroll |
| **Ctrl** (hold) | Slow, pixel-precise movement |
| **Shift+CapsLock** or **Ctrl+CapsLock** | Real CapsLock toggle (caps letters) |

## Global scroll hotkeys (work anytime, no mouse mode needed)

| Key | Action |
|---|---|
| **Ctrl+Alt+↓** | Scroll down — hold to keep scrolling |
| **Ctrl+Alt+↑** | Scroll up — hold to keep scrolling |
| **+ Shift** | Turbo scroll (3×) |

Great for reading webpages and terminal output: keep hands on the keyboard, no mode toggle needed. The scroll always targets the **focused** window — if the cursor is parked elsewhere when you press the chord, KeyMouse snaps it over the active window first, so terminals scroll correctly too.

Movement accelerates smoothly the longer you hold — tap for pixel nudges, hold to fly across the screen. All other keys pass through normally, and outside mouse mode the keyboard is completely untouched.

## Tray menu (right-click the dot)

- **Activate/Deactivate mouse mode** (left-clicking the dot also toggles)
- **Start with Windows**
- **Exit** — cleanly unhooks the keyboard

## Build from source

```
g++ -O2 -static -mwindows -municode keymouse.cpp -o keymouse.exe -lgdi32 -lshell32 -ladvapi32 -luser32
```

## Notes

- Single-instance: launching twice just tells you it's already running.
- The keyboard hook is refreshed every 60 s to guard against Windows silently dropping slow low-level hooks.
- Elevated (admin) windows won't receive injected input unless KeyMouse itself runs elevated — that's a Windows security rule, not a bug.
