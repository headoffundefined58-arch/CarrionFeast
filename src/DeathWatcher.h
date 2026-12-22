#pragma once

#include "Common.h"

namespace CF
{
	/// Listens for death / hit events, builds a KillInfo, and forwards it to
	/// CarrionManager. Kept separate from spawning so the event sink stays
	/// tiny and noexcept (an exception in a sink can crash the game).
	class DeathWatcher
	{
	public:
		static DeathWatcher& Get();

		void Install();

	private:
		DeathWatcher() = default;
	};
}
