#include "PCH.h"

#include "Settings.h"

namespace
{
	using IniMap = std::unordered_map<std::string, std::string>;

	constexpr const char* kIniPath = "Data\\SKSE\\Plugins\\CarrionFeast.ini";
	constexpr const char* kIniPathAlt = "..\\Data\\SKSE\\Plugins\\CarrionFeast.ini";

	[[nodiscard]] std::string Trim(std::string a_value)
	{
		const auto first = a_value.find_first_not_of(" \t\r\n");
		if (first == std::string::npos) {
			return {};
		}
		const auto last = a_value.find_last_not_of(" \t\r\n");
		return a_value.substr(first, last - first + 1);
	}

	void ParseIni(std::istream& a_stream, IniMap& a_out)
	{
		std::string line;
		while (std::getline(a_stream, line)) {
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			const std::string trimmed = Trim(line);
			if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#' || trimmed[0] == '[') {
				continue;
			}
			const auto eq = trimmed.find('=');
			if (eq == std::string::npos) {
				continue;
			}
			std::string key = Trim(trimmed.substr(0, eq));
			std::string value = Trim(trimmed.substr(eq + 1));
			if (const auto semi = value.find(" ;"); semi != std::string::npos) {
				value = Trim(value.substr(0, semi));
			}
			a_out.insert_or_assign(std::move(key), std::move(value));
		}
	}

	[[nodiscard]] bool GetBool(const IniMap& m, const char* k, bool d)
	{
		const auto it = m.find(k);
		if (it == m.end()) {
			return d;
		}
		const auto& v = it->second;
		return v == "1" || v == "true" || v == "True" || v == "yes" || v == "on";
	}

	[[nodiscard]] int GetInt(const IniMap& m, const char* k, int d)
	{
		const auto it = m.find(k);
		if (it == m.end()) {
			return d;
		}
		try {
			return std::stoi(it->second);
		} catch (...) {
			return d;
		}
	}

	[[nodiscard]] float GetFloat(const IniMap& m, const char* k, float d)
	{
		const auto it = m.find(k);
		if (it == m.end()) {
			return d;
		}
		try {
			const float v = std::stof(it->second);
			return (v == v) ? v : d;   // reject NaN
		} catch (...) {
			return d;
		}
	}

	[[nodiscard]] std::string GetStr(const IniMap& m, const char* k, const char* d)
	{
		const auto it = m.find(k);
		return it == m.end() ? std::string{ d } : it->second;
	}

	/// Accepts 0xRRGGBBAA form IDs. Empty / 0 -> 0 (disabled).
	[[nodiscard]] std::uint32_t GetForm(const IniMap& m, const char* k)
	{
		const auto it = m.find(k);
		if (it == m.end()) {
			return 0;
		}
		try {
			const auto v = std::stoul(it->second, nullptr, 0);
			return static_cast<std::uint32_t>(v);
		} catch (...) {
			return 0;
		}
	}

	[[nodiscard]] float Clamp(float v, float lo, float hi) noexcept
	{
		if (!(v == v)) {
			return lo;
		}
		return std::clamp(v, lo, hi);
	}

	[[nodiscard]] std::filesystem::path ResolveIniPath()
	{
		std::error_code ec;
		for (const char* candidate : { kIniPath, kIniPathAlt }) {
			if (std::filesystem::exists(candidate, ec)) {
				return std::filesystem::path{ candidate };
			}
		}
		return std::filesystem::path{ kIniPath };
	}
}

namespace CF
{
	Settings& Settings::Get()
	{
		static Settings instance;
		return instance;
	}

	void Settings::Load()
	{
		IniMap m;
		const auto path = ResolveIniPath();
		if (std::ifstream in(path); in.good()) {
			ParseIni(in, m);
		}

		enabled = GetBool(m, "bEnabled", true);
		spawnGore = GetBool(m, "bSpawnGore", true);
		spawnHead = GetBool(m, "bSpawnHead", true);
		spawnLimb = GetBool(m, "bSpawnLimb", true);
		spawnCorpse = GetBool(m, "bSpawnCorpse", true);
		spawnFeces = GetBool(m, "bSpawnFeces", true);
		herbivoreGrazing = GetBool(m, "bHerbivoreGrazing", true);

		noticeRadius = Clamp(GetFloat(m, "fNoticeRadius", noticeRadius), 100.0f, 20000.0f);
		eatDistance = Clamp(GetFloat(m, "fEatDistance", eatDistance), 20.0f, 1000.0f);
		goreEatSeconds = Clamp(GetFloat(m, "fGoreEatSeconds", goreEatSeconds), 0.5f, 60.0f);
		headEatSeconds = Clamp(GetFloat(m, "fHeadEatSeconds", headEatSeconds), 0.5f, 60.0f);
		limbEatSeconds = Clamp(GetFloat(m, "fLimbEatSeconds", limbEatSeconds), 0.5f, 60.0f);
		corpseEatSeconds = Clamp(GetFloat(m, "fCorpseEatSeconds", corpseEatSeconds), 0.5f, 120.0f);
		plantEatSeconds = Clamp(GetFloat(m, "fPlantEatSeconds", plantEatSeconds), 0.5f, 60.0f);
		goreLifetime = Clamp(GetFloat(m, "fGoreLifetime", goreLifetime), 10.0f, 3600.0f);
		headLifetime = Clamp(GetFloat(m, "fHeadLifetime", headLifetime), 10.0f, 86400.0f);
		limbLifetime = Clamp(GetFloat(m, "fLimbLifetime", limbLifetime), 10.0f, 86400.0f);
		corpseLifetime = Clamp(GetFloat(m, "fCorpseLifetime", corpseLifetime), 10.0f, 86400.0f);
		fecesLifetime = Clamp(GetFloat(m, "fFecesLifetime", fecesLifetime), 10.0f, 86400.0f);
		scanIntervalSeconds = Clamp(GetFloat(m, "fScanIntervalSeconds", scanIntervalSeconds), 0.1f, 5.0f);

		goreChance = Clamp(GetFloat(m, "fGoreChance", goreChance), 0.0f, 100.0f);
		headChance = Clamp(GetFloat(m, "fHeadChance", headChance), 0.0f, 100.0f);
		limbChance = Clamp(GetFloat(m, "fLimbChance", limbChance), 0.0f, 100.0f);
		fecesChance = Clamp(GetFloat(m, "fFecesChance", fecesChance), 0.0f, 100.0f);

		gorePerKill = Clamp(GetInt(m, "iGorePerKill", gorePerKill), 0, 16);
		maxActiveRemains = Clamp(GetInt(m, "iMaxActiveRemains", maxActiveRemains), 8, 512);
		maxEatersPerRemains = Clamp(GetInt(m, "iMaxEatersPerRemains", maxEatersPerRemains), 1, 8);

		goreForm = GetForm(m, "uGoreForm");
		headForm = GetForm(m, "uHeadForm");
		limbForm = GetForm(m, "uLimbForm");
		corpseForm = GetForm(m, "uCorpseForm");
		grassForm = GetForm(m, "uGrassForm");
		leavesForm = GetForm(m, "uLeavesForm");
		fecesForm = GetForm(m, "uFecesForm");
		goreFormSource = GetStr(m, "sGoreFormSource", "");

		remainsScale = Clamp(GetFloat(m, "fRemainsScale", remainsScale), 0.1f, 5.0f);
		suppressOriginalDecal = GetBool(m, "bSuppressOriginalDecal", false);
		eatAnimCarnivore = GetStr(m, "sEatAnimCarnivore", eatAnimCarnivore.c_str());
		eatAnimScavenger = GetStr(m, "sEatAnimScavenger", eatAnimScavenger.c_str());
		eatAnimHerbivore = GetStr(m, "sEatAnimHerbivore", eatAnimHerbivore.c_str());
		playEatAnimation = GetBool(m, "bPlayEatAnimation", true);

		verbose = Clamp(GetInt(m, "iVerbose", verbose), 0, 2);
	}
}
