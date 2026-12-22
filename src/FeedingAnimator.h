#pragma once

#include "Common.h"

namespace CF
{
	/// Owns the "beast walks to carrion, plays an eat animation, consumes it"
	/// loop. Runs on the main thread via Tick() from main.cpp.
	///
	/// Design note: we deliberately do NOT hook AI packages. Instead we drive
	/// a lightweight state machine with MoveTo + NotifyAnimationGraph, which
	/// is far more robust across AI overhauls and can be switched off cleanly.
	class FeedingAnimator
	{
	public:
		static FeedingAnimator& Get();

		void Install();

		/// Called each tick with the current remains snapshot. Returns the set
		/// of remains kinds that were fully consumed this frame, so the caller
		/// (CarrionManager) can convert them into feces.
		void Tick(double a_now);

		/// Force-stop all eating (on load/revert).
		void Reset();

		/// How many creatures are currently in an eat/approach state.
		[[nodiscard]] std::size_t ActiveEaters() const noexcept { return g_active; }

	private:
		FeedingAnimator() = default;

		static std::atomic<std::size_t> g_active;
	};
}
