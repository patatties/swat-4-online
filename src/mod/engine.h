#pragma once

#include <string>

namespace engine {

// Hooks two exported functions of the game's Engine.dll: level loading and console commands.
bool Install();

// True while the level behind the main menu is loaded.
bool InMenu();

// Joins a server ("a.b.c.d:port") as if the player typed it in; any thread. Runs in Pump.
void Join(const std::string& address);

// Runs a console command in Pump; any thread.
void Command(const std::wstring& command);

// Called once per frame on the game's own thread.
void Pump();

}  // namespace engine
