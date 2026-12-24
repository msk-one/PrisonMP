#pragma once

#include <string>

// Lab control for development (Windows only, off unless the game starts with
// PRISONMP_LAB_CONTROL=1 in its environment). The proxy then reads commands
// from %LOCALAPPDATA%\PrisonMP\lab\<pid>.txt (the file is removed once
// read, and stays for the next poll while another program holds it), one per
// line:
//   capture NAME   saves the next presented frame, overlays included, as
//                  lab\captures\NAME.png (NAME: letters, digits, '_', '-')
//   click X Y      clicks the resource UI at game client pixel X, Y as the
//                  mouse hook would, without moving the real mouse
//   chat TEXT      sends TEXT as if typed in the chat box (a /command runs
//                  like a typed one)
//   key NAME       presses a bound key (prisonmp.bindKey) as if pressed in
//                  the game window
// Each command and its result is logged (event=lab-...).

namespace prisonmp::lab {

using LogFn = void (*)(const char* line);
using ChatFn = void (*)(const std::string& text);
using KeyFn = void (*)(const std::string& key);

// Reads the environment once; true when lab control is on.
bool Init(LogFn log, ChatFn chat, KeyFn key);
// Network thread: reads and runs pending commands (at most every 250 ms).
void Poll();
// Game render thread, in SwapBuffers after the overlays are drawn: takes a
// pending capture.
void OnFrame(void* deviceContext);

} // namespace prisonmp::lab
