#pragma once

#include "Common.h"

namespace CF
{
	/// Infers what a creature eats from its race/keywords. This is the "what
	/// monster eats corpses, what eats grass" reasoning engine. No external
	/// mod API required: NGD heads/MC gore are represented by our own spawned
	/// remains, so classification is purely vanilla-race based.
	class DietTable
	{
	public:
		static DietTable& Get();

		/// Map an actor to a diet. Races are identified by editor ID where
		/// available (stable) and by FormID as fallback.
		[[nodiscard]] Diet Classify(const RE::Actor* a_actor) const;

		/// Can this eater consume this remains kind?
		[[nodiscard]] bool CanEat(Diet a_diet, RemainsKind a_kind) const noexcept;

		/// True for creatures that actively hunt prey (kill -> corpse remains).
		[[nodiscard]] bool IsPredator(const RE::Actor* a_actor) const;

		/// True for creatures that should be attracted to fresh gore.
		[[nodiscard]] bool IsCarrionSeeker(const RE::Actor* a_actor) const;

		/// Debug label.
		[[nodiscard]] const char* RaceName(const RE::Actor* a_actor) const;

	private:
		DietTable() = default;

		[[nodiscard]] Diet ClassifyRace(const RE::TESRace* a_race) const;
	};
}
