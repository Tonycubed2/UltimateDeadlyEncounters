// UDEEventLog 2 - SKSE plugin for Ultimate Deadly Encounters (tonycubed2)
//
// 1. Event log. Gives the Papyrus script SOT_EventLog two native functions:
//      Bool StartNewLogNative(String header)  - starts the log fresh (called at every save load)
//      LogNative(String line)                 - adds one line
//    The log goes where the other SKSE logs go:
//      Documents\My Games\Skyrim Special Edition\SKSE\UDE_EventLog.log
//    Each line starts with the real time of day.
// 2. Enemy assassins (Assassins.cpp): rare enemies who stalk the player and land a real sneak attack.
//    Based on Enemy Sneak Attacks by nekomancer519, used with permission. GPL-3.0-or-later.
//
// SPDX-License-Identifier: GPL-3.0-or-later (with the modding exceptions of CommonLibSSE-NG)

#include <Windows.h>

#include "Assassins.h"

SKSEPluginInfo(
	.Version = REL::Version{ 2, 0, 0, 0 },
	.Name = "UDEEventLog"sv,
	.Author = "tonycubed2"sv,
	.StructCompatibility = SKSE::StructCompatibility::Independent,
	.RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary)

namespace
{
	std::mutex g_lock;

	std::filesystem::path LogPath()
	{
		const auto dir = SKSE::log::log_directory();
		if (!dir) {
			return {};
		}
		return *dir / "UDE_EventLog.log";
	}

	std::string TimeOfDay(bool a_withDate)
	{
		SYSTEMTIME st{};
		GetLocalTime(&st);
		if (a_withDate) {
			return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
		}
		return std::format("{:02}:{:02}:{:02}", st.wHour, st.wMinute, st.wSecond);
	}

	bool StartNewLogNative(RE::StaticFunctionTag*, RE::BSFixedString a_header)
	{
		std::lock_guard lock(g_lock);
		const auto      path = LogPath();
		if (path.empty()) {
			return false;
		}
		std::ofstream file(path, std::ios::out | std::ios::trunc | std::ios::binary);
		if (!file) {
			return false;
		}
		file << a_header.c_str() << "\r\n"
			 << "Log started " << TimeOfDay(true) << " (starts fresh at every save load)\r\n";
		return true;
	}

	void LogNative(RE::StaticFunctionTag*, RE::BSFixedString a_line)
	{
		UDE::Log(a_line.c_str());
	}

	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* a_vm)
	{
		a_vm->RegisterFunction("StartNewLogNative"sv, "SOT_EventLog"sv, StartNewLogNative);
		a_vm->RegisterFunction("LogNative"sv, "SOT_EventLog"sv, LogNative);
		return true;
	}
}

namespace UDE
{
	void Log(std::string_view a_line)
	{
		std::lock_guard lock(g_lock);
		const auto      path = LogPath();
		if (path.empty()) {
			return;
		}
		std::ofstream file(path, std::ios::out | std::ios::app | std::ios::binary);
		if (file) {
			file << "[" << TimeOfDay(false) << "] " << a_line << "\r\n";
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse, SKSE::InitInfo{ .trampoline = true, .trampolineSize = 64 });
	logger::info("UDEEventLog {} loading, game {}", SKSE::GetPluginVersion().string(), a_skse->RuntimeVersion().string());
	if (auto* papyrus = SKSE::GetPapyrusInterface(); !papyrus || !papyrus->Register(RegisterPapyrus)) {
		return false;
	}
	Assassins::OnPluginLoad();
	if (auto* messaging = SKSE::GetMessagingInterface(); !messaging || !messaging->RegisterListener(Assassins::OnMessage)) {
		logger::error("could not listen for SKSE messages: enemy assassins are inactive");
	}
	return true;
}
