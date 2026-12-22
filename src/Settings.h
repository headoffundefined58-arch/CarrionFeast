#pragma once

#include "Common.h"

namespace CF
{
	/// All tunables read from Data/SKSE/Plugins/CarrionFeast.ini.
	/// Loaded once on kDataLoaded, re-readable via Reload().
	class Settings
	{
	public:
		static Settings& Get();

		void Load();
		void Reload() { Load(); }

		// --- master switches -------------------------------------------------
		bool enabled{ true };
		bool spawnGore{ true };
		bool spawnHead{ true };
		bool spawnLimb{ true };
		bool spawnCorpse{ true };
		bool spawnFeces{ true };
		bool herbivoreGrazing{ true };

		// --- distance / timing ----------------------------------------------
		float noticeRadius{ 2500.0f };      // how far a beast notices carrion (cm)
		float eatDistance{ 90.0f };         // how close before "eating" state
		float goreEatSeconds{ 5.0f };
		float headEatSeconds{ 7.0f };
		float limbEatSeconds{ 6.0f };
		float corpseEatSeconds{ 14.0f };
		float plantEatSeconds{ 9.0f };
		float goreLifetime{ 180.0f };       // despawn if ignored (s)
		float headLifetime{ 300.0f };
		float limbLifetime{ 300.0f };
		float corpseLifetime{ 600.0f };
		float fecesLifetime{ 420.0f };
		float scanIntervalSeconds{ 0.5f };  // AI scan cadence

		// --- probabilities ---------------------------------------------------
		float goreChance{ 100.0f };         // chance to spawn gore at a kill
		float headChance{ 65.0f };          // decapitated head drop
		float limbChance{ 55.0f };
		float fecesChance{ 100.0f };

		// --- counts ----------------------------------------------------------
		int   gorePerKill{ 3 };             // MC-style "every chunk" behaviour
		int   maxActiveRemains{ 128 };      // hard cap, protects performance
		int   maxEatersPerRemains{ 1 };

		// --- base FormIDs ----------------------------------------------------
		// The three reference mods expose no stable C++ API (MC gore is an
		// EXPL/HAZD effect, NGD heads are runtime severed-head actors). So the
		// plugin spawns its OWN remains using base objects configured here.
		// Point these at MC/NGD/VioLens objects (or vanilla meat/bone/dung) to
		// get the exact look. 0 = disabled. Format: 0x00XXYYZZ~Mod.esp form
		// handles are resolved at load; raw 32-bit plugin IDs used here.
		std::uint32_t goreForm{ 0 };
		std::uint32_t headForm{ 0 };
		std::uint32_t limbForm{ 0 };
		std::uint32_t corpseForm{ 0 };
		std::uint32_t grassForm{ 0 };
		std::uint32_t leavesForm{ 0 };
		std::uint32_t fecesForm{ 0 };
		std::string   goreFormSource{ "" };   // optional "Mod.esp" for load-order lookup

		// --- visuals / animation --------------------------------------------
		float remainsScale{ 1.0f };
		bool  suppressOriginalDecal{ false };
		// Animation event names sent through NotifyAnimationGraph.
		std::string eatAnimCarnivore{ "CarrionFeastEat" };
		std::string eatAnimScavenger{ "CarrionFeastGnaw" };
		std::string eatAnimHerbivore{ "CarrionFeastGraze" };
		bool  playEatAnimation{ true };

		// --- logging ---------------------------------------------------------
		int   verbose{ 1 };

	private:
		Settings() = default;
	};
}
