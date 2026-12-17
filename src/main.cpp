// Copyright (c) 2026 Ryan Zabcik
// SPDX-License-Identifier: MIT

#include "AddressLibrary.h"
#include "Hooks.h"
#include "Logger.h"
#include "Settings.h"
#include "Version.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdint>

namespace SKSE
{
	using PluginHandle = std::uint32_t;

	struct PluginInfo
	{
		enum : std::uint32_t
		{
			kInfoVersion = 1
		};

		std::uint32_t infoVersion;
		const char*   name;
		std::uint32_t version;
	};

	struct SKSEInterface
	{
		std::uint32_t skseVersion;
		std::uint32_t runtimeVersion;
		std::uint32_t editorVersion;
		std::uint32_t isEditor;
		void* (*QueryInterface)(std::uint32_t a_id);
		PluginHandle (*GetPluginHandle)();
		std::uint32_t (*GetReleaseIndex)();
		const void* (*GetPluginInfo)(const char* a_name);
	};

	struct MessagingInterface
	{
		enum : std::uint32_t
		{
			kInterfaceID = 5,
			kVersion = 2
		};

		enum : std::uint32_t
		{
			kPostLoad = 0,
			kPostPostLoad = 1,
			kPreLoadGame = 2,
			kPostLoadGame = 3,
			kSaveGame = 4,
			kDeleteGame = 5,
			kInputLoaded = 6,
			kNewGame = 7,
			kDataLoaded = 8
		};

		struct Message
		{
			const char*   sender;
			std::uint32_t type;
			std::uint32_t dataLen;
			void*         data;
		};

		using EventCallback = void (*)(Message* a_msg);

		std::uint32_t interfaceVersion;
		bool (*RegisterListener)(PluginHandle a_listener, const char* a_sender, EventCallback a_callback);
		bool (*Dispatch)(PluginHandle a_sender, std::uint32_t a_messageType, void* a_data, std::uint32_t a_dataLen, const char* a_receiver);
		void* (*GetEventDispatcher)(std::uint32_t a_dispatcherId);
	};

	struct UnpackedVersion
	{
		std::uint16_t major;
		std::uint16_t minor;
		std::uint16_t build;
		std::uint16_t sub;
	};

	constexpr UnpackedVersion UnpackRuntimeVersion(std::uint32_t a_ver) noexcept
	{
		return {
			static_cast<std::uint16_t>((a_ver >> 24) & 0x0FF),
			static_cast<std::uint16_t>((a_ver >> 16) & 0x0FF),
			static_cast<std::uint16_t>((a_ver >> 4) & 0xFFF),
			static_cast<std::uint16_t>(a_ver & 0x00F)
		};
	}

	// Skyrim SE 1.5.97.0 packed SKSE version = (1 << 24) | (5 << 16) | (97 << 4) | 0 = 0x01050610
	inline constexpr std::uint32_t RUNTIME_SSE_1_5_97 = 0x01050610;
}

namespace
{
	SKSE::UnpackedVersion g_runtimeVer{};

	void OnSKSEMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) {
			return;
		}

		// Install on kPostPostLoad so po3_MoonMod.dll (which installs on kPostLoad) has already applied its hooks
		if (a_msg->type == SKSE::MessagingInterface::kPostPostLoad) {
			GetSettings().Load();
			Log::Info(
				"Settings loaded: bFixStars={}, bFixMoons={}, bVerboseLogging={}, po3_MoonMod.ini detected={}",
				GetSettings().fixStars,
				GetSettings().fixMoons,
				GetSettings().verboseLogging,
				GetSettings().hasPo3MoonIni);

			AddressLibrary addrLib;
			std::string    err;
			if (!addrLib.LoadForRuntime(g_runtimeVer.major, g_runtimeVer.minor, g_runtimeVer.build, g_runtimeVer.sub, &err)) {
				Log::Error("Address Library load failed: {}", err);
				return;
			}
			Log::Info("Loaded Address Library ({} entries)", addrLib.Size());

			if (Hooks::Install(addrLib)) {
				Log::Info("SkyPrecisionFix hooks installed successfully.");
			} else {
				Log::Warn("SkyPrecisionFix completed hook installation with warnings (check messages above).");
			}
		} else if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
			Hooks::OnDataLoaded();
		}
	}
}

extern "C" __declspec(dllexport) bool SKSEPlugin_Query(const SKSE::SKSEInterface* a_skse, SKSE::PluginInfo* a_info)
{
	Log::Init(L"SkyPrecisionFix");

	if (!a_skse || !a_info) {
		return false;
	}

	a_info->infoVersion = SKSE::PluginInfo::kInfoVersion;
	a_info->name = Version::PROJECT.data();
	a_info->version = Version::MAJOR;

	if (a_skse->isEditor) {
		Log::Info("Loaded inside Creation Kit; marking incompatible.");
		return false;
	}

	g_runtimeVer = SKSE::UnpackRuntimeVersion(a_skse->runtimeVersion);
	Log::Info(
		"SkyPrecisionFix v{} querying on Skyrim runtime {}.{}.{}.{} (raw 0x{:08X})",
		Version::VERSION_STR,
		g_runtimeVer.major, g_runtimeVer.minor, g_runtimeVer.build, g_runtimeVer.sub,
		a_skse->runtimeVersion);

	if (a_skse->runtimeVersion != SKSE::RUNTIME_SSE_1_5_97) {
		Log::Error(
			"Unsupported Skyrim SE version {}.{}.{}.{}; this build targets Skyrim SE 1.5.97.0.",
			g_runtimeVer.major, g_runtimeVer.minor, g_runtimeVer.build, g_runtimeVer.sub);
		return false;
	}

	return true;
}

extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const SKSE::SKSEInterface* a_skse)
{
	Log::Init(L"SkyPrecisionFix");
	if (!a_skse) {
		return false;
	}

	g_runtimeVer = SKSE::UnpackRuntimeVersion(a_skse->runtimeVersion);
	const auto handle = a_skse->GetPluginHandle();

	auto* messaging = static_cast<SKSE::MessagingInterface*>(
		a_skse->QueryInterface(SKSE::MessagingInterface::kInterfaceID));
	if (!messaging || messaging->interfaceVersion < 1) {
		Log::Error("Failed to query SKSE MessagingInterface.");
		return false;
	}

	if (!messaging->RegisterListener(handle, "SKSE", &OnSKSEMessage)) {
		Log::Error("Failed to register SKSE message listener.");
		return false;
	}

	Log::Info("SkyPrecisionFix v{} loaded; waiting for kPostPostLoad.", Version::VERSION_STR);
	return true;
}
