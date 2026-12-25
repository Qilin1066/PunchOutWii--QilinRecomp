// Windows: signing out, restarting and shutting down, which the system tells a program that has
// windows by a message to them, and not through its console (SetConsoleCtrlHandler's documentation:
// a program with user32 loaded gets neither CTRL_LOGOFF_EVENT nor CTRL_SHUTDOWN_EVENT); SDL doesn't
// take that message, so the game was ended on the spot, a save being written with it. (Toy Commander's.)
#pragma once

#include <chrono>

namespace qilin::host {

// A window that is never shown takes the message, on a thread of its own: `ask` is called (it asks
// the main loop to end as at the window's close) and the system is held until the program has ended,
// at most `limit` (it ends one that hasn't answered after five seconds). A sign-out that the player or
// another program cancels changes nothing. False where the window can't be made: the game goes on
// without. Nothing on the other systems (true).
//
// Once, AFTER the program's own window is made: SDL sets the program's DPI awareness as its video
// starts, and Windows doesn't take that once the program has a window.
bool watch_session_end(void (*ask)(), std::chrono::milliseconds limit = std::chrono::milliseconds(4800));
// That window (an HWND) once it is there, or null (tests).
void* session_window();

}  // namespace qilin::host
