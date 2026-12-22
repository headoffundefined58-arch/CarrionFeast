#include "PCH.h"

#include "DietTable.h"

// ---------------------------------------------------------------------------
// CarrionFeast - "what monster eats what" inference engine.
//
// The classification is deliberately vanilla-only.  NGD heads / MC gore are
// represented by our own spawned remains (RemainsKind), so there is no need
// to probe third-party mod APIs here.  Everything is derived from the eater's
// race editor ID first (stable across SE/AE and across address libraries),
// then from its vanilla keywords and race flags as a fallback.
//
// Rationale for the diet buckets:
//   * Carnivore - a hunter that kills and then eats the fresh body.
//   * Scavenger - will not chase prey, but happily eats carrion / heads /
//     limbs left behind by something else.
//   * Omnivore - humanoids and a few opportunistic animals (boar, horker).
//   * Herbivore - strictly grazes; must never be attracted to gore.
//   * None      - constructs, elementals and ghosts have no digestive tract.
// ---------------------------------------------------------------------------

namespace
{
	using CF::Diet;

	struct DietRule
	{
		std::string_view token;  // lowercase substring of the race editor ID
		Diet             diet;
	};

	// Highest priority.  These must be tested BEFORE the generic meat rules:
	// "DragonPriest" contains "Dragon", "DwarvenSpider" contains "Spider",
	// and "IceWraith" contains "Wraith" - a naive contains-check would turn
	// non-eating spirits and automata into predators.
	constexpr std::array<DietRule, 10> kNonFeedingRules{ {
		{ "centurion"sv, Diet::kNone },   // Dwarven Centurion: clockwork, no biology
		{ "sphere"sv, Diet::kNone },      // Dwarven Sphere: clockwork
		{ "dwarven"sv, Diet::kNone },     // any other Dwarven automaton (incl. spider)
		{ "automaton"sv, Diet::kNone },
		{ "golem"sv, Diet::kNone },       // conjured construct
		{ "atronach"sv, Diet::kNone },    // elemental, no body to feed
		{ "wraith"sv, Diet::kNone },      // Ice Wraith / spectral undead
		{ "ghost"sv, Diet::kNone },
		{ "spectral"sv, Diet::kNone },
		{ "dragonpriest"sv, Diet::kNone },// spirit, not a dragon
	} };

	// Pure grazers / browsers.  Tests complete before any meat rule so that a
	// modded "DeerWolf" style race still resolves to the safer plant eater.
	constexpr std::array<DietRule, 7> kHerbivoreRules{ {
		{ "mammoth"sv, Diet::kHerbivore },
		{ "horse"sv, Diet::kHerbivore },
		{ "sheep"sv, Diet::kHerbivore },
		{ "goat"sv, Diet::kHerbivore },
		{ "deer"sv, Diet::kHerbivore },
		{ "elk"sv, Diet::kHerbivore },
		{ "cow"sv, Diet::kHerbivore },
	} };

	// Active hunters.  Order is specific-first purely for readability; every
	// entry resolves to the same diet.  Draugr / Skeever / Riekling also show
	// up in scavenger-ish lists, but they do hunt, so the predator bucket wins
	// (IsPredator must be true for them).
	constexpr std::array<DietRule, 20> kCarnivoreRules{ {
		{ "chaurusflyer"sv, Diet::kCarnivore },
		{ "chaurus"sv, Diet::kCarnivore },
		{ "sabrecat"sv, Diet::kCarnivore },
		{ "snowfox"sv, Diet::kCarnivore },
		{ "fox"sv, Diet::kCarnivore },
		{ "frosttroll"sv, Diet::kCarnivore },
		{ "troll"sv, Diet::kCarnivore },
		{ "werewolf"sv, Diet::kCarnivore },
		{ "wolf"sv, Diet::kCarnivore },
		{ "dog"sv, Diet::kCarnivore },
		{ "bear"sv, Diet::kCarnivore },
		{ "dragon"sv, Diet::kCarnivore },
		{ "falmer"sv, Diet::kCarnivore },
		{ "gargoyle"sv, Diet::kCarnivore },
		{ "skeever"sv, Diet::kCarnivore },
		{ "riekling"sv, Diet::kCarnivore },
		{ "lurker"sv, Diet::kCarnivore },
		{ "dremora"sv, Diet::kCarnivore },
		{ "draugr"sv, Diet::kCarnivore },
		{ "spider"sv, Diet::kCarnivore },   // organic spider only; automata filtered above
	} };

	// Undead / blighted humanoids that eat carrion but do not actively hunt.
	constexpr std::array<DietRule, 6> kScavengerRules{ {
		{ "hagraven"sv, Diet::kScavenger },
		{ "afflicted"sv, Diet::kScavenger },
		{ "burnt"sv, Diet::kScavenger },
		{ "ashes"sv, Diet::kScavenger },
		{ "skeleton"sv, Diet::kScavenger },
		{ "zombie"sv, Diet::kScavenger },
	} };

	// Opportunistic omnivores.  Horker is listed as "omnivore leaning
	// scavenger" by the design notes; the enum has no such middle ground, so
	// it lands here (it still qualifies as a carrion seeker).
	constexpr std::array<DietRule, 2> kOmnivoreRules{ {
		{ "boar"sv, Diet::kOmnivore },
		{ "horker"sv, Diet::kOmnivore },
	} };

	/// Case-insensitive substring test, token is expected to be lowercase.
	/// Avoids allocating a lowered copy on every classification and avoids
	/// locale-dependent std::tolower behaviour.
	[[nodiscard]] bool ContainsFolded(std::string_view a_text,
	                                  std::string_view a_token) noexcept
	{
		if (a_token.empty() || a_token.size() > a_text.size()) {
			return false;
		}

		const std::size_t last = a_text.size() - a_token.size();
		for (std::size_t i = 0; i <= last; ++i) {
			bool equal = true;
			for (std::size_t j = 0; j < a_token.size(); ++j) {
				unsigned char c = static_cast<unsigned char>(a_text[i + j]);
				if (c >= 'A' && c <= 'Z') {
					c = static_cast<unsigned char>(c - 'A' + 'a');
				}
				if (c != static_cast<unsigned char>(a_token[j])) {
					equal = false;
					break;
				}
			}
			if (equal) {
				return true;
			}
		}
		return false;
	}

	template <std::size_t N>
	[[nodiscard]] bool MatchesAny(const std::array<DietRule, N>& a_rules,
	                              std::string_view                 a_editorID) noexcept
	{
		for (const auto& rule : a_rules) {
			if (ContainsFolded(a_editorID, rule.token)) {
				return true;
			}
		}
		return false;
	}

	/// Keyword fallback.  Iterating the race's KWDA array directly (the
	/// members are stable in every NG release) rather than relying on a
	/// newer helper also works for modded keyword editor IDs that contain
	/// the vanilla token as a substring.
	[[nodiscard]] bool HasKeywordToken(const RE::TESRace* a_race,
	                                   std::string_view   a_token) noexcept
	{
		if (!a_race || !a_race->keywords) {
			return false;
		}

		for (std::uint32_t i = 0; i < a_race->numKeywords; ++i) {
			const auto* keyword = a_race->keywords[i];
			if (!keyword) {
				continue;
			}
			const char* id = keyword->GetFormEditorID();
			if (id && ContainsFolded(id, a_token)) {
				return true;
			}
		}
		return false;
	}

	[[nodiscard]] constexpr std::string_view SafeID(const char* a_id) noexcept
	{
		return a_id ? std::string_view{ a_id } : std::string_view{};
	}

	constexpr std::array<const char*, 5> kDietNames{ {
		"None", "Carnivore", "Scavenger", "Omnivore", "Herbivore",
	} };

	constexpr std::array<const char*, 9> kRemainsNames{ {
		"None", "Gore", "Head", "Limb", "Corpse", "Grass", "Leaves", "Feces", "Total",
	} };
}

namespace CF
{
	// -----------------------------------------------------------------------
	// Singleton
	// -----------------------------------------------------------------------
	DietTable& DietTable::Get()
	{
		static DietTable instance;
		return instance;
	}

	// -----------------------------------------------------------------------
	// Classification
	// -----------------------------------------------------------------------
	Diet DietTable::Classify(const RE::Actor* a_actor) const
	{
		if (!a_actor) {
			return Diet::kNone;
		}
		return ClassifyRace(a_actor->GetRace());
	}

	Diet DietTable::ClassifyRace(const RE::TESRace* a_race) const
	{
		if (!a_race) {
			return Diet::kNone;
		}

		// Race flags first: children never feed in this plugin, regardless of
		// what keyword/editor ID they carry.  stl::enumeration::all() is the
		// bit test provided by CommonLibSSE-NG.
		if (a_race->data.flags.all(RE::RACE_DATA::Flag::kChild)) {
			return Diet::kNone;
		}

		// Automata keyword is authoritative even if a mod gives the race a
		// misleading editor ID such as "Spider".
		if (HasKeywordToken(a_race, "actortypedwarven"sv)) {
			return Diet::kNone;
		}

		const std::string_view editorID = SafeID(a_race->GetFormEditorID());

		// Editor ID is the primary signal: stable across SE/AE and unaffected
		// by address-library updates.  Non-feeding and plant rules are checked
		// first because their tokens can be substrings of meat tokens.
		if (MatchesAny(kNonFeedingRules, editorID)) {
			return Diet::kNone;
		}
		if (MatchesAny(kHerbivoreRules, editorID)) {
			return Diet::kHerbivore;
		}
		if (MatchesAny(kCarnivoreRules, editorID)) {
			return Diet::kCarnivore;
		}
		if (MatchesAny(kScavengerRules, editorID)) {
			return Diet::kScavenger;
		}
		if (MatchesAny(kOmnivoreRules, editorID)) {
			return Diet::kOmnivore;
		}

		// Fallback to vanilla keywords.  Humanoids get omnivore so they can
		// still investigate a corpse; animals get scavenger so an unknown
		// creature is not completely inert.
		if (HasKeywordToken(a_race, "actortypenpc"sv)) {
			return Diet::kOmnivore;
		}
		if (HasKeywordToken(a_race, "actortypeundead"sv)) {
			return Diet::kScavenger;
		}
		if (HasKeywordToken(a_race, "actortypeanimal"sv) ||
		    HasKeywordToken(a_race, "actortypecreature"sv)) {
			return Diet::kScavenger;
		}

		// Deliberately biased toward "let it eat carrion" rather than doing
		// nothing for an unrecognised race.
		return Diet::kScavenger;
	}

	// -----------------------------------------------------------------------
	// Queries
	// -----------------------------------------------------------------------
	bool DietTable::CanEat(Diet a_diet, RemainsKind a_kind) const noexcept
	{
		switch (a_diet) {
		case Diet::kCarnivore:
		case Diet::kScavenger:
			// Fresh meat only: corpses, gore piles, heads and limbs.
			return a_kind == RemainsKind::kCorpse ||
			       a_kind == RemainsKind::kGore ||
			       a_kind == RemainsKind::kHead ||
			       a_kind == RemainsKind::kLimb;

		case Diet::kOmnivore:
			return IsCarrion(a_kind) || IsPlant(a_kind);

		case Diet::kHerbivore:
			return a_kind == RemainsKind::kGrass ||
			       a_kind == RemainsKind::kLeaves;

		case Diet::kNone:
		default:
			return false;
		}
	}

	bool DietTable::IsPredator(const RE::Actor* a_actor) const
	{
		return Classify(a_actor) == Diet::kCarnivore;
	}

	bool DietTable::IsCarrionSeeker(const RE::Actor* a_actor) const
	{
		const Diet diet = Classify(a_actor);
		return diet == Diet::kCarnivore ||
		       diet == Diet::kScavenger ||
		       diet == Diet::kOmnivore;
	}

	const char* DietTable::RaceName(const RE::Actor* a_actor) const
	{
		if (!a_actor) {
			return "unknown";
		}

		const auto* race = a_actor->GetRace();
		if (!race) {
			return "unknown";
		}

		const char* id = race->GetFormEditorID();
		return (id && *id) ? id : "unknown";
	}

	// -----------------------------------------------------------------------
	// Common.h pure helpers (kept in this TU so Common.h stays include-only)
	// -----------------------------------------------------------------------
	const char* DietName(Diet a_diet) noexcept
	{
		const auto idx = static_cast<std::size_t>(a_diet);
		return idx < kDietNames.size() ? kDietNames[idx] : "Unknown";
	}

	const char* RemainsName(RemainsKind a_kind) noexcept
	{
		const auto idx = static_cast<std::size_t>(a_kind);
		return idx < kRemainsNames.size() ? kRemainsNames[idx] : "Unknown";
	}
}
