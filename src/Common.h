#pragma once

// ---------------------------------------------------------------------------
// CarrionFeast - shared vocabulary for the whole plugin.
//
// Pure data + pure helpers only. No engine calls on the hot path. Every module
// (DeathWatcher / DietTable / FeedingAnimator / CarrionManager / Settings)
// agrees on these types; this file is the contract that keeps parallel work
// from diverging at link time.
// ---------------------------------------------------------------------------

namespace CF
{
	/// What a creature eats. Ordering is stable; do not reorder.
	enum class Diet : std::uint8_t
	{
		kNone = 0,
		kCarnivore,   // actively hunts / eats fresh meat
		kScavenger,   // eats carrion, offal, heads, limbs
		kOmnivore,    // eats meat and plants
		kHerbivore    // eats grass / leaves, never carrion
	};

	/// A physical remains entity the plugin spawns at a kill site.
	enum class RemainsKind : std::uint8_t
	{
		kNone = 0,
		kGore,        // MC-style gore pile / chunk of flesh
		kHead,        // NGD-style severed head
		kLimb,        // VioLens-style severed limb
		kCorpse,      // whole body (predator's kill / prey)
		kGrass,       // graze target for herbivores
		kLeaves,      // browse target for herbivores
		kFeces,       // digestion end product (drawn, then despawns)
		kTotal
	};

	/// State machine for a single remains entity being consumed.
	enum class FeedState : std::uint8_t
	{
		kFresh = 0,   // just spawned, no eater yet
		kClaimed,     // a creature has claimed it and is approaching
		kEating,      // creature is playing the eat animation
		kConsumed     // fully eaten -> convert to feces + despawn
	};

	[[nodiscard]] constexpr bool IsCarrion(RemainsKind a_kind) noexcept
	{
		return a_kind == RemainsKind::kGore || a_kind == RemainsKind::kHead ||
		       a_kind == RemainsKind::kLimb || a_kind == RemainsKind::kCorpse;
	}

	[[nodiscard]] constexpr bool IsPlant(RemainsKind a_kind) noexcept
	{
		return a_kind == RemainsKind::kGrass || a_kind == RemainsKind::kLeaves;
	}

	[[nodiscard]] const char* DietName(Diet a_diet) noexcept;
	[[nodiscard]] const char* RemainsName(RemainsKind a_kind) noexcept;

	/// Monotonic seconds. steady_clock ignores game timescale changes, which a
	/// "chew for 4 seconds" timer must not inherit.
	[[nodiscard]] inline double NowSeconds() noexcept
	{
		using clock = std::chrono::steady_clock;
		return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
	}

	/// A single spawned remains entity tracked by CarrionManager.
	struct Remains
	{
		RE::ActorHandle        source{};
		RE::ObjectRefHandle    ref{};
		RemainsKind            kind{ RemainsKind::kNone };
		FeedState              state{ FeedState::kFresh };
		RE::ActorHandle        eater{};
		double                 spawnedAt{ 0.0 };
		double                 eatStartedAt{ 0.0 };
		float                  posX{ 0.0f };
		float                  posY{ 0.0f };
		float                  posZ{ 0.0f };
		bool                   persistent{ false };
	};

	/// Request handed from DeathWatcher to CarrionManager. Plain data so it can
	/// cross a SKSE task boundary safely.
	struct KillInfo
	{
		RE::ActorHandle victim{};
		RE::ActorHandle killer{};
		RE::ActorHandle player{};
		float           posX{ 0.0f };
		float           posY{ 0.0f };
		float           posZ{ 0.0f };
		bool            victimHumanoid{ false };
		bool            victimIsPrey{ false };
		double          at{ 0.0 };
	};
}
