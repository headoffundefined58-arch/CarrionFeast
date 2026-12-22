#pragma once

#include "Common.h"

namespace CF
{
	/// Spawns and lifecycle-manages every remains entity. DeathWatcher hands it
	/// KillInfo; FeedingAnimator consumes entries; CarrionManager turns fully
	/// eaten remains into feces and despawns them.
	class CarrionManager
	{
	public:
		static CarrionManager& Get();

		void Install();

		/// Enqueue a kill to be processed on the next main-thread tick.
		void OnKill(const KillInfo& a_info);

		/// Main-thread tick: drain kills, spawn remains, expire stale entries,
		/// and hand consumption/feces work to the right place.
		void Tick(double a_now);

		/// Serialize active remains so saves preserve half-eaten piles.
		void Save(SKSE::SerializationInterface* a_intfc);
		void Load(SKSE::SerializationInterface* a_intfc);
		void Revert();

		[[nodiscard]] std::size_t ActiveCount() const noexcept;

		/// Debug: list kinds currently in the world (used by the test/log pass).
		void DumpState() const;

	private:
		CarrionManager() = default;
	};
}
