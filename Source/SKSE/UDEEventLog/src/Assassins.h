// Enemy assassins for Ultimate Deadly Encounters (tonycubed2).
// Based on Enemy Sneak Attacks 1.0.1 by nekomancer519 (Nexus 204741), used with permission.
// SPDX-License-Identifier: GPL-3.0-or-later (with the modding exceptions of CommonLibSSE-NG)
#pragma once

namespace UDE
{
	// one line in Documents\My Games\Skyrim Special Edition\SKSE\UDE_EventLog.log (Main.cpp)
	void Log(std::string_view a_line);
}

namespace Assassins
{
	void OnPluginLoad();                                   // serialization + messaging (SKSEPluginLoad)
	void OnMessage(SKSE::MessagingInterface::Message* a_msg);
}
