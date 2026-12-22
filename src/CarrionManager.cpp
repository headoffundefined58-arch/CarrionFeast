#include "PCH.h"

#include "CarrionManager.h"
#include "FeedingAnimator.h"
#include "RemainsStore.h"
#include "Settings.h"

#include <functional>
#include <iterator>

// ---------------------------------------------------------------------------
// CarrionFeast - 残骸实体生成 / 过期清理 / 粪便转化 / 存档
//
// 【模块间接口约定（与 FeedingAnimator 对齐）】
// 1. 双方唯一的数据桥是 RemainsStore.h 声明的 CF::RemainsStore；其成员函数
//    实现在本 .cpp 中（CarrionManager.cpp），FeedingAnimator.cpp 只 include
//    RemainsStore.h，不要重复定义这些符号。
// 2. CarrionManager 负责生产：按 KillInfo 在尸体位置 PlaceAtMe 自己的残骸
//    实体，state 置 kFresh，写入 RemainsStore；同时负责过期 despawn、上限裁剪、
//    把 kConsumed 条目转成 kFeces，以及存档序列化/重建。
// 3. FeedingAnimator 负责消费：通过 RemainsStore::Snapshot()/WithLock() 读取
//    活跃残骸，把 Remains.state 推进到 kClaimed/kEating/kConsumed，并写
//    Remains.eater；它绝不调用 RemainsStore::Erase()，kConsumed 条目的移除
//    与粪便转化一律由 CarrionManager 负责。kFeces 不是食物（IsCarrion/IsPlant
//    均为 false，FeedingAnimator 也会显式跳过），避免"吃了拉、拉了又被吃"。
// 4. CarrionManager::Tick(a_now) 的固定顺序：
//    drain KillInfo 队列 -> 生成残骸 -> 检测 kConsumed 转粪便 -> 过期 despawn
//    -> 上限裁剪 -> CF::FeedingAnimator::Get().Tick(a_now)。
//    进食状态机完全在 FeedingAnimator 内部自管理，不新增任何 .h 接口。
//
// 【为什么自己生成残骸】
// MaximumCarnage 的碎肉是 EXPL/HAZD 特效、NGD 的头颅是运行时 actor、VioLens
// 只管击杀动画——三者都没有稳定的 C++ API。用 Settings 里的 FormID 生成
// "自己的"引用（可指向 MC/NGD/vanilla 的肉/骨/粪便对象）即可与三模组解耦。
// ---------------------------------------------------------------------------

namespace
{
	using CF::FeedState;
	using CF::KillInfo;
	using CF::Remains;
	using CF::RemainsKind;
	using CF::RemainsStore;
	using CF::Settings;

	// SKSE 序列化：record 类型 + 版本号。插件 UID 由 main.cpp 统一注册
	// （'CRFE'），本模块只在回调里读写自己的 'CFRM' record，不再重复
	// SetUniqueID 以免覆盖 main.cpp 的注册。
	constexpr std::uint32_t kSaveType{ 'CFRM' };
	constexpr std::uint32_t kSaveVersion{ 1 };
	constexpr std::uint32_t kRecordBytes{ 36 };  // u32 + 4*u8 + 3*f32 + f64 + 2*u32

	static_assert(sizeof(std::uint32_t) == 4 && sizeof(float) == 4 && sizeof(double) == 8);

	constexpr std::size_t kMaxQueuedKills{ 512 };
	constexpr int         kMaxGorePerKill{ 16 };

	// 读档后不能直接在 SKSE 的 Load 回调里调 PlaceObjectAtMe：此刻世界/单元格
	// 可能还没完全就绪。先缓存解析过的数据，等 Tick 里世界可用时再重建引用。
	struct PendingLoad
	{
		RE::FormID  formID{ 0 };
		RemainsKind kind{ RemainsKind::kNone };
		FeedState   state{ FeedState::kFresh };
		float       posX{ 0.0f };
		float       posY{ 0.0f };
		float       posZ{ 0.0f };
		double      age{ 0.0 };
		bool        persistent{ false };
	};

	std::mutex           g_killQueueLock;
	std::vector<KillInfo> g_killQueue;

	std::mutex              g_pendingLoadLock;
	std::vector<PendingLoad> g_pendingLoads;

	// FormID 解析失败时每个 (kind, formID) 只警告一次，避免每次击杀刷屏。
	std::mutex                        g_warnedFormsLock;
	std::unordered_set<std::uint64_t> g_warnedForms;

	std::once_flag g_installOnce;

	// xorshift32：击杀和生成都在主线程，且频率低，不需要锁，也不需要
	// 每次都构造 <random> 的分布对象。
	std::uint32_t g_rngState{ 0 };

	[[nodiscard]] std::uint32_t NextRand() noexcept
	{
		std::uint32_t s = g_rngState;
		if (s == 0) {
			s = static_cast<std::uint32_t>(
				std::chrono::steady_clock::now().time_since_epoch().count()) ^
			    static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&g_rngState));
			if (s == 0) {
				s = 0x9E3779B9u;
			}
		}
		s ^= s << 13;
		s ^= s >> 17;
		s ^= s << 5;
		g_rngState = s;
		return s;
	}

	[[nodiscard]] float Random01() noexcept
	{
		return static_cast<float>(NextRand() & 0x00FFFFFFu) / 16777216.0f;
	}

	[[nodiscard]] float RandomRange(float a_min, float a_max) noexcept
	{
		return a_min + Random01() * (a_max - a_min);
	}

	/// Settings 里的概率按 0..100 配置（如 headChance=65），不是 0..1。
	[[nodiscard]] bool RollPercent(float a_percent) noexcept
	{
		if (a_percent <= 0.0f) {
			return false;
		}
		if (a_percent >= 100.0f) {
			return true;
		}
		return Random01() * 100.0f < a_percent;
	}

	[[nodiscard]] float LifetimeFor(RemainsKind a_kind, const Settings& a_cfg) noexcept
	{
		switch (a_kind) {
		case RemainsKind::kGore:
			return a_cfg.goreLifetime;
		case RemainsKind::kHead:
			return a_cfg.headLifetime;
		case RemainsKind::kLimb:
			return a_cfg.limbLifetime;
		case RemainsKind::kCorpse:
		case RemainsKind::kGrass:
		case RemainsKind::kLeaves:
			return a_cfg.corpseLifetime;
		case RemainsKind::kFeces:
			return a_cfg.fecesLifetime;
		default:
			return 180.0f;
		}
	}

	[[nodiscard]] std::pair<std::uint32_t, std::string_view> FormConfigFor(
		RemainsKind a_kind, const Settings& a_cfg) noexcept
	{
		switch (a_kind) {
		case RemainsKind::kGore:
			return { a_cfg.goreForm, a_cfg.goreFormSource };
		case RemainsKind::kHead:
			return { a_cfg.headForm, {} };
		case RemainsKind::kLimb:
			return { a_cfg.limbForm, {} };
		case RemainsKind::kCorpse:
			return { a_cfg.corpseForm, {} };
		case RemainsKind::kGrass:
			return { a_cfg.grassForm, {} };
		case RemainsKind::kLeaves:
			return { a_cfg.leavesForm, {} };
		case RemainsKind::kFeces:
			return { a_cfg.fecesForm, {} };
		default:
			return { 0, {} };
		}
	}

	/// 把 ini 里的 FormID 解析成可放置的 base object。
	/// 0 表示用户主动关闭该类别，静默跳过；非零但查不到则警告一次并跳过，
	/// 绝不退回默认物件（否则用户以为自己配的 MC/NGD 对象生效了）。
	[[nodiscard]] RE::TESBoundObject* ResolveBaseForm(
		std::uint32_t    a_formID,
		std::string_view a_source,
		RemainsKind      a_kind)
	{
		if (a_formID == 0) {
			return nullptr;
		}

		RE::TESForm* form = nullptr;
		auto*  dh = RE::TESDataHandler::GetSingleton();

		// goreFormSource 形如 "MaximumCarnage.esp"，此时 ini 里填的是插件本地
		// FormID（高字节 0x00），通过 DataHandler 按插件名换算运行时 FormID。
		if (dh && !a_source.empty() && (a_formID & 0xFF000000u) == 0) {
			form = dh->LookupForm(a_formID, a_source);
			if (form) {
				spdlog::debug("[CF] goreFormSource='{}' 解析本地 0x{:08X} -> 0x{:08X}",
					a_source, a_formID, form->GetFormID());
			}
		}

		if (!form) {
			// 已含 load-order 索引的运行时 FormID（或未提供 source）直接查全局表。
			// 注意：不能用 LookupByID<TESBoundObject>，NG v3.6.0 的 FormTraits
			// 没有实例化 As<TESBoundObject>()，只能先拿 TESForm* 再判断 IsBoundObject。
			form = RE::TESForm::LookupByID(a_formID);
		}

		if (!form || !form->IsBoundObject()) {
			const std::uint64_t key =
				(static_cast<std::uint64_t>(a_formID) << 8) | static_cast<std::uint8_t>(a_kind);
			bool firstWarn = false;
			{
				std::scoped_lock lock{ g_warnedFormsLock };
				firstWarn = g_warnedForms.insert(key).second;
			}
			if (firstWarn) {
				spdlog::warn(
					"[CF] 无法解析 {} 的 base FormID 0x{:08X}（source='{}'），已跳过生成；"
					"请检查 ini 中的 FormID 与 load order",
					CF::RemainsName(a_kind), a_formID, a_source);
			}
			return nullptr;
		}

		return static_cast<RE::TESBoundObject*>(form);
	}

	/// NG v3.6.0 没有公开的 TESObjectREFR::Delete()，而 Disable() 会把引用从
	/// 世界里移除并置 kDisabled 标志；非持久化动态引用在卸载单元格后由引擎回收。
	/// 不调用 SetDelete(true)，避免把已删除标志写进存档。
	void Despawn(const RE::ObjectRefHandle& a_handle) noexcept
	{
		if (!a_handle) {
			return;
		}
		try {
			auto ptr = a_handle.get();
			auto* ref = ptr.get();
			if (!ref || ref->IsDisabled()) {
				return;
			}
			ref->Disable();
		} catch (...) {
			spdlog::warn("[CF] despawn 残骸引用时异常，已忽略");
		}
	}

	/// 在 anchor 所在单元格/世界空间里放置一个 base object，并移动到指定坐标。
	/// PlaceObjectAtMe 使用 anchor 的位置、角度与单元格；偏移只有几十厘米，
	/// 因此不会跨出当前单元格，随后用 SetPosition 精确定位即可。
	[[nodiscard]] bool PlaceRemains(
		RE::TESObjectREFR*     a_anchor,
		RE::TESBoundObject*    a_base,
		RemainsKind            a_kind,
		float                  a_x,
		float                  a_y,
		float                  a_z,
		const RE::ActorHandle& a_source,
		double                 a_now,
		double                 a_spawnedAt = -1.0,
		FeedState              a_state = FeedState::kFresh)
	{
		if (!a_anchor || !a_base) {
			return false;
		}

		try {
			auto placed = a_anchor->PlaceObjectAtMe(a_base, false);
			auto* ref = placed.get();
			if (!ref) {
				spdlog::warn("[CF] PlaceObjectAtMe 未能创建 {} 实体", CF::RemainsName(a_kind));
				return false;
			}

			ref->SetPosition(a_x, a_y, a_z);

			Remains item;
			item.source = a_source;
			item.ref = ref->GetHandle();
			item.kind = a_kind;
			item.state = a_state;
			item.eater = {};
			item.spawnedAt = (a_spawnedAt < 0.0) ? a_now : a_spawnedAt;
			item.eatStartedAt = 0.0;
			item.posX = a_x;
			item.posY = a_y;
			item.posZ = a_z;
			item.persistent = false;
			RemainsStore::Get().Push(std::move(item));
			return true;
		} catch (...) {
			spdlog::error("[CF] 生成 {} 实体时异常，已跳过", CF::RemainsName(a_kind));
			return false;
		}
	}

	[[nodiscard]] RE::TESObjectREFR* FindAnchor(const KillInfo* a_info = nullptr) noexcept
	{
		if (a_info) {
			auto victimPtr = a_info->victim.get();
			if (auto* victim = victimPtr.get()) {
				return victim;
			}
			auto playerPtr = a_info->player.get();
			if (auto* player = playerPtr.get()) {
				return player;
			}
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		return player ? static_cast<RE::TESObjectREFR*>(player) : nullptr;
	}

	/// 一次击杀的所有残骸生成。按 Settings 的开关与概率分支，绝不生成默认物件。
	void ProcessKill(const KillInfo& a_info, double a_now)
	{
		const auto& cfg = Settings::Get();
		if (!cfg.enabled || cfg.maxActiveRemains <= 0) {
			return;
		}

		auto* anchor = FindAnchor(&a_info);
		if (!anchor || (!anchor->GetParentCell() && !anchor->GetWorldspace())) {
			// 尸体/玩家都没加载在有单元格的世界里，此时生成必然失败。
			return;
		}

		RE::NiPoint3 origin{ a_info.posX, a_info.posY, a_info.posZ };
		if (origin.x == 0.0f && origin.y == 0.0f && origin.z == 0.0f) {
			origin = anchor->GetPosition();
		}

		// 一次击杀内按 kind 缓存 base form，避免每块碎肉都查一次全局表。
		std::unordered_map<RemainsKind, RE::TESBoundObject*> bases;

		const auto spawnOne = [&](RemainsKind a_kind, float a_xySpread, float a_zMin, float a_zMax) -> bool {
			const auto it = bases.find(a_kind);
			RE::TESBoundObject* base = (it != bases.end()) ? it->second : nullptr;
			if (it == bases.end()) {
				const auto [formID, source] = FormConfigFor(a_kind, cfg);
				base = ResolveBaseForm(formID, source, a_kind);
				bases.emplace(a_kind, base);
			}
			if (!base) {
				return false;
			}

			const float dx = (a_xySpread > 0.0f) ? RandomRange(-a_xySpread, a_xySpread) : 0.0f;
			const float dy = (a_xySpread > 0.0f) ? RandomRange(-a_xySpread, a_xySpread) : 0.0f;
			const float dz = RandomRange(a_zMin, a_zMax);
			return PlaceRemains(anchor, base, a_kind,
				origin.x + dx, origin.y + dy, origin.z + dz, a_info.victim, a_now);
		};

		std::size_t spawned = 0;
		const int   goreCount = std::clamp(cfg.gorePerKill, 0, kMaxGorePerKill);

		if (a_info.victimHumanoid) {
			// 人形：MC 风格的"每处伤口一块碎肉" + 概率断头 + 概率断肢。
			const bool wantGore = cfg.spawnGore && goreCount > 0 && RollPercent(cfg.goreChance);
			for (int i = 0; i < goreCount && wantGore; ++i) {
				spawned += spawnOne(RemainsKind::kGore, 65.0f, 5.0f, 25.0f) ? 1 : 0;
			}
			if (cfg.spawnHead && RollPercent(cfg.headChance)) {
				spawned += spawnOne(RemainsKind::kHead, 30.0f, 15.0f, 35.0f) ? 1 : 0;
			}
			if (cfg.spawnLimb && RollPercent(cfg.limbChance)) {
				spawned += spawnOne(RemainsKind::kLimb, 50.0f, 5.0f, 25.0f) ? 1 : 0;
			}
		} else {
			// 猎物/动物：整尸可食 + 少量碎肉。非人形但非 prey 也走这条分支，
			// 免得普通野生动物击杀后什么都不掉。
			if (cfg.spawnCorpse) {
				spawned += spawnOne(RemainsKind::kCorpse, 25.0f, 5.0f, 15.0f) ? 1 : 0;
			}
			const bool wantGore = cfg.spawnGore && goreCount > 0 && RollPercent(cfg.goreChance);
			for (int i = 0; i < goreCount && wantGore; ++i) {
				spawned += spawnOne(RemainsKind::kGore, 55.0f, 5.0f, 20.0f) ? 1 : 0;
			}
		}

		if (cfg.verbose > 0 && spawned > 0) {
			spdlog::debug("[CF] 击杀生成 {} 个残骸（humanoid={}, prey={}）",
				spawned, a_info.victimHumanoid, a_info.victimIsPrey);
		}
	}

	/// 用句柄集合做删除，避免"先收集下标、再按下标 Erase"时因其他模块
	/// 并发改动导致下标漂移、误删别人的条目。
	void EraseByHandles(const std::vector<RE::ObjectRefHandle>& a_handles)
	{
		if (a_handles.empty()) {
			return;
		}
		// BSPointerHandle::native_handle() 不是 const 成员，不能直接比较 const 句柄；
		// 用它的 friend operator== 既安全又无需改动句柄。
		RemainsStore::Get().WithLock([&](std::vector<Remains>& items) {
			std::erase_if(items, [&](const Remains& r) {
				return std::find(a_handles.begin(), a_handles.end(), r.ref) != a_handles.end();
			});
		});
	}

	/// FeedingAnimator 把某条目置为 kConsumed 后，在原地生成粪便并移除旧条目。
	/// 先在锁内摘除 consumed 条目，防止同一帧被重复处理，再在锁外做引擎调用。
	void ProcessConsumed(double a_now)
	{
		const auto& cfg = Settings::Get();
		const auto  items = RemainsStore::Get().Snapshot();
		std::vector<RE::ObjectRefHandle> consumedHandles;
		std::vector<Remains>             consumed;
		for (const auto& item : items) {
			if (item.state == FeedState::kConsumed) {
				consumedHandles.push_back(item.ref);
				consumed.push_back(item);
			}
		}
		if (consumed.empty()) {
			return;
		}
		EraseByHandles(consumedHandles);

		RE::TESBoundObject* fecesBase = nullptr;
		if (cfg.spawnFeces && RollPercent(cfg.fecesChance)) {
			const auto [formID, source] = FormConfigFor(RemainsKind::kFeces, cfg);
			fecesBase = ResolveBaseForm(formID, source, RemainsKind::kFeces);
		}

		auto* anchor = FindAnchor();
		if (anchor && fecesBase) {
			for (const auto& item : consumed) {
				// 粪便落在被吃掉的残骸原位，略抬高避免埋进地面。
				PlaceRemains(anchor, fecesBase, RemainsKind::kFeces,
					item.posX, item.posY, item.posZ + 5.0f, item.source, a_now);
			}
		}

		for (const auto& h : consumedHandles) {
			Despawn(h);
		}
	}

	/// 过期清理：未被吃的 fresh 按对应 Lifetime 消失，kFeces 按 fecesLifetime
	/// 消失。kClaimed/kEating 完全跳过：这两个状态由 FeedingAnimator 的占用表
	/// 管理，清理它们会让对方占位表与 RemainsStore 失同步；对方在食客死亡时会
	/// 主动复原为 kFresh，下一帧再走正常过期路径。
	void ExpireStale(double a_now)
	{
		const auto& cfg = Settings::Get();
		const auto  items = RemainsStore::Get().Snapshot();
		std::vector<RE::ObjectRefHandle> expired;
		for (const auto& item : items) {
			if (item.state != FeedState::kFresh) {
				continue;
			}
			auto ptr = item.ref.get();
			auto* ref = ptr.get();
			if (!ref) {
				// 引擎或其他模组已删除该引用，清掉我们的追踪条目。
				expired.push_back(item.ref);
				continue;
			}
			const double elapsed = a_now - item.spawnedAt;
			const float  lifetime = (item.kind == RemainsKind::kFeces) ?
			                            std::max(0.0f, cfg.fecesLifetime) :
			                            std::max(0.0f, LifetimeFor(item.kind, cfg));
			if (elapsed >= lifetime) {
				expired.push_back(item.ref);
			}
		}
		if (expired.empty()) {
			return;
		}
		EraseByHandles(expired);
		for (const auto& h : expired) {
			Despawn(h);
		}
	}

	/// 硬上限保护：只淘汰最旧的 fresh 条目，正在被吃的残骸不动，
	/// 否则会出现"野兽吃一半，肉凭空消失"。
	void EnforceCap()
	{
		const int cap = Settings::Get().maxActiveRemains;
		if (cap < 0) {
			return;
		}
		const auto items = RemainsStore::Get().Snapshot();
		if (items.size() <= static_cast<std::size_t>(cap)) {
			return;
		}

		std::vector<const Remains*> fresh;
		for (const auto& item : items) {
			if (item.state == FeedState::kFresh) {
				fresh.push_back(&item);
			}
		}
		std::sort(fresh.begin(), fresh.end(), [](const Remains* a, const Remains* b) {
			return a->spawnedAt < b->spawnedAt;
		});

		const std::size_t excess = items.size() - static_cast<std::size_t>(cap);
		const std::size_t count = std::min(excess, fresh.size());
		std::vector<RE::ObjectRefHandle> drop;
		drop.reserve(count);
		for (std::size_t i = 0; i < count; ++i) {
			drop.push_back(fresh[i]->ref);
		}
		EraseByHandles(drop);
		for (const auto& h : drop) {
			Despawn(h);
		}
	}

	/// 读档缓存落地：世界可用时重建引用，并按存档时的"已存活时长"续算 Lifetime，
	/// 避免读档后残骸瞬间过期或永不过期。
	void MaterializePendingLoads(double a_now)
	{
		std::vector<PendingLoad> pending;
		{
			std::scoped_lock lock{ g_pendingLoadLock };
			if (g_pendingLoads.empty()) {
				return;
			}
			pending.swap(g_pendingLoads);
		}

		auto* anchor = FindAnchor();
		if (!anchor || (!anchor->GetParentCell() && !anchor->GetWorldspace())) {
			// 世界还没就绪，放回队列等下一帧。
			std::scoped_lock lock{ g_pendingLoadLock };
			g_pendingLoads.insert(g_pendingLoads.end(),
				std::make_move_iterator(pending.begin()), std::make_move_iterator(pending.end()));
			return;
		}

		std::size_t restored = 0;
		for (const auto& p : pending) {
			auto* form = RE::TESForm::LookupByID(p.formID);
			if (!form || !form->IsBoundObject()) {
				continue;
			}
			// 直接把存档里的存活时长/状态带入 PlaceRemains，避免再回头改
			// vector.back()（那样可能与另一模块的 Push 竞态）。
			const FeedState state = (p.state == FeedState::kConsumed) ?
			                            FeedState::kFresh :
			                            p.state;
			const bool ok = PlaceRemains(anchor, static_cast<RE::TESBoundObject*>(form),
				p.kind, p.posX, p.posY, p.posZ, {},
				a_now, a_now - std::max(0.0, p.age), state);
			if (ok) {
				++restored;
			}
		}

		if (Settings::Get().verbose > 0) {
			spdlog::info("[CF] 读档重建 {} 个残骸实体", restored);
		}
	}
}

namespace CF
{
	// -----------------------------------------------------------------------
	// RemainsStore：定义在 RemainsStore.h、实现放在本 .cpp，
	// 供 FeedingAnimator.cpp 共享同一进程内实例。
	// -----------------------------------------------------------------------
	RemainsStore& RemainsStore::Get()
	{
		static RemainsStore instance;
		return instance;
	}

	void RemainsStore::WithLock(std::function<void(std::vector<Remains>&)> a_fn)
	{
		if (!a_fn) {
			return;
		}
		std::scoped_lock lock{ m_lock };
		a_fn(m_items);
	}

	std::vector<Remains> RemainsStore::Snapshot() const
	{
		std::scoped_lock lock{ m_lock };
		return m_items;
	}

	void RemainsStore::Erase(std::size_t a_index)
	{
		std::scoped_lock lock{ m_lock };
		if (a_index < m_items.size()) {
			m_items.erase(m_items.begin() + static_cast<std::ptrdiff_t>(a_index));
		}
	}

	void RemainsStore::Push(Remains a_remains)
	{
		std::scoped_lock lock{ m_lock };
		m_items.push_back(std::move(a_remains));
	}

	std::size_t RemainsStore::Size() const
	{
		std::scoped_lock lock{ m_lock };
		return m_items.size();
	}

	// -----------------------------------------------------------------------
	// CarrionManager
	// -----------------------------------------------------------------------
	CarrionManager& CarrionManager::Get()
	{
		static CarrionManager instance;
		return instance;
	}

	void CarrionManager::Install()
	{
		// 存档回调由 main.cpp 在 SKSEPluginLoad 里统一注册并直接调用
		// Save/Load/Revert；这里不重复 SetUniqueID，否则会覆盖 main.cpp 的 'CRFE'。
		std::call_once(g_installOnce, [] {
			spdlog::info("[CF] CarrionManager 已安装（record 0x{:08X} v{}）",
				kSaveType, kSaveVersion);
		});
	}

	void CarrionManager::OnKill(const KillInfo& a_info)
	{
		// 事件回调尽可能短：只拷贝 POD KillInfo，不在回调里碰引擎生成逻辑。
		std::scoped_lock lock{ g_killQueueLock };
		if (g_killQueue.size() >= kMaxQueuedKills) {
			spdlog::warn("[CF] 击杀队列已满（{}），丢弃新事件", kMaxQueuedKills);
			return;
		}
		g_killQueue.push_back(a_info);
	}

	void CarrionManager::Tick(double a_now)
	{
		// 异常绝不允许逃出主线程 Tick，否则整帧后续模块（含 FeedingAnimator）都不跑。
		try {
			std::vector<KillInfo> kills;
			{
				std::scoped_lock lock{ g_killQueueLock };
				kills.swap(g_killQueue);
			}
			for (const auto& kill : kills) {
				try {
					ProcessKill(kill, a_now);
				} catch (...) {
					spdlog::error("[CF] 处理单次击杀异常，已跳过");
				}
			}

			MaterializePendingLoads(a_now);
			ProcessConsumed(a_now);
			ExpireStale(a_now);
			EnforceCap();

			// 进食状态机由 FeedingAnimator 自管理，固定在本帧末尾推进。
			FeedingAnimator::Get().Tick(a_now);

			// 对方在本帧刚置出的 kConsumed 当帧就能转成粪便，无需等下一帧。
			// ProcessConsumed 是幂等的：已摘除的条目不会再次出现。
			ProcessConsumed(a_now);
		} catch (...) {
			spdlog::error("[CF] CarrionManager::Tick 抛出异常，已跳过本帧");
		}
	}

	void CarrionManager::Save(SKSE::SerializationInterface* a_intfc)
	{
		if (!a_intfc) {
			return;
		}
		try {
			const auto items = RemainsStore::Get().Snapshot();
			const double now = NowSeconds();
			std::uint32_t written = 0;

			for (const auto& item : items) {
				auto refPtr = item.ref.get();
				auto* ref = refPtr.get();
				if (!ref) {
					continue;
				}
				auto* base = ref->GetObjectReference();
				if (!base) {
					continue;
				}
				if (!a_intfc->OpenRecord(kSaveType, kSaveVersion)) {
					spdlog::warn("[CF] OpenRecord 失败，残骸存档提前中止");
					break;
				}

				auto sourcePtr = item.source.get();
				auto* sourceActor = sourcePtr.get();
				auto eaterPtr = item.eater.get();
				auto* eaterActor = eaterPtr.get();
				const auto pos = ref->GetPosition();

				const std::uint32_t formID = base->GetFormID();
				const std::uint8_t  kind = static_cast<std::uint8_t>(item.kind);
				const std::uint8_t  state = static_cast<std::uint8_t>(item.state);
				const std::uint8_t  persistent = item.persistent ? 1 : 0;
				const std::uint8_t  reserved = 0;
				const float         posX = pos.x;
				const float         posY = pos.y;
				const float         posZ = pos.z;
				// 存"已存活时长"而非 steady_clock 绝对值：跨进程/重启后绝对值没有意义。
				const double        age = std::max(0.0, now - item.spawnedAt);
				const std::uint32_t sourceID = sourceActor ? sourceActor->GetFormID() : 0;
				const std::uint32_t eaterID = eaterActor ? eaterActor->GetFormID() : 0;

				// 逐字段写，规避结构体对齐/填充差异；当前平台统一小端。
				a_intfc->WriteRecordData(formID);
				a_intfc->WriteRecordData(kind);
				a_intfc->WriteRecordData(state);
				a_intfc->WriteRecordData(persistent);
				a_intfc->WriteRecordData(reserved);
				a_intfc->WriteRecordData(posX);
				a_intfc->WriteRecordData(posY);
				a_intfc->WriteRecordData(posZ);
				a_intfc->WriteRecordData(age);
				a_intfc->WriteRecordData(sourceID);
				a_intfc->WriteRecordData(eaterID);
				++written;
			}

			if (Settings::Get().verbose > 0) {
				spdlog::info("[CF] 存档写入 {} 条活跃残骸", written);
			}
		} catch (...) {
			spdlog::error("[CF] 残骸存档写入异常");
		}
	}

	void CarrionManager::Load(SKSE::SerializationInterface* a_intfc)
	{
		// 读档前必须清掉上一局的世界状态：Load 回调只会在本插件有数据时被调用到，
		// 但无论有没有我们的 record，上一局的残骸都不应残留。
		Revert();
		if (!a_intfc) {
			return;
		}

		try {
			std::vector<PendingLoad> pending;
			std::uint32_t            type = 0;
			std::uint32_t            version = 0;
			std::uint32_t            length = 0;

			while (a_intfc->GetNextRecordInfo(type, version, length)) {
				if (type != kSaveType || version > kSaveVersion || length < kRecordBytes) {
					continue;
				}

				std::uint32_t formID = 0;
				std::uint8_t  kind = 0;
				std::uint8_t  state = 0;
				std::uint8_t  persistent = 0;
				std::uint8_t  reserved = 0;
				float         posX = 0.0f;
				float         posY = 0.0f;
				float         posZ = 0.0f;
				double        age = 0.0;
				std::uint32_t sourceID = 0;
				std::uint32_t eaterID = 0;

				if (a_intfc->ReadRecordData(formID) != sizeof(formID) ||
					a_intfc->ReadRecordData(kind) != sizeof(kind) ||
					a_intfc->ReadRecordData(state) != sizeof(state) ||
					a_intfc->ReadRecordData(persistent) != sizeof(persistent) ||
					a_intfc->ReadRecordData(reserved) != sizeof(reserved) ||
					a_intfc->ReadRecordData(posX) != sizeof(posX) ||
					a_intfc->ReadRecordData(posY) != sizeof(posY) ||
					a_intfc->ReadRecordData(posZ) != sizeof(posZ) ||
					a_intfc->ReadRecordData(age) != sizeof(age) ||
					a_intfc->ReadRecordData(sourceID) != sizeof(sourceID) ||
					a_intfc->ReadRecordData(eaterID) != sizeof(eaterID)) {
					spdlog::warn("[CF] 残骸存档记录不完整，已跳过一条");
					break;  // 流已错位，继续读只会读出垃圾
				}

				if (kind == static_cast<std::uint8_t>(RemainsKind::kNone) ||
					kind >= static_cast<std::uint8_t>(RemainsKind::kTotal) ||
					state > static_cast<std::uint8_t>(FeedState::kConsumed)) {
					continue;
				}

				// FormID 在两次读档之间可能因 load order 变化而漂移，优先让 SKSE 翻译。
				RE::FormID resolved = 0;
				if (!a_intfc->ResolveFormID(formID, resolved) || resolved == 0) {
					resolved = formID;
				}
				if (!RE::TESForm::LookupByID(resolved)) {
					continue;
				}

				PendingLoad p;
				p.formID = resolved;
				p.kind = static_cast<RemainsKind>(kind);
				p.state = static_cast<FeedState>(state);
				p.posX = posX;
				p.posY = posY;
				p.posZ = posZ;
				p.age = std::max(0.0, age);
				p.persistent = persistent != 0;
				// sourceID / eaterID 仅用于旧版兼容占位；ActorHandle 不能跨存档恢复，
				// 进食者在读档后由 FeedingAnimator 按距离重新挑选。
				(void)sourceID;
				(void)eaterID;
				pending.push_back(p);
			}

			{
				std::scoped_lock lock{ g_pendingLoadLock };
				g_pendingLoads = std::move(pending);
			}
			if (Settings::Get().verbose > 0) {
				spdlog::info("[CF] 已读取 {} 条残骸存档记录，等待世界就绪后重建",
					g_pendingLoads.size());
			}
		} catch (...) {
			spdlog::error("[CF] 残骸存档读取异常");
		}
	}

	void CarrionManager::Revert()
	{
		try {
			{
				std::scoped_lock lock{ g_killQueueLock };
				g_killQueue.clear();
			}
			{
				std::scoped_lock lock{ g_pendingLoadLock };
				g_pendingLoads.clear();
			}
			RemainsStore::Get().WithLock([](std::vector<Remains>& items) {
				items.clear();
			});
			FeedingAnimator::Get().Reset();
		} catch (...) {
			spdlog::error("[CF] Revert 异常");
		}
	}

	std::size_t CarrionManager::ActiveCount() const noexcept
	{
		return RemainsStore::Get().Size();
	}

	void CarrionManager::DumpState() const
	{
		const auto items = RemainsStore::Get().Snapshot();
		std::array<std::size_t, static_cast<std::size_t>(RemainsKind::kTotal)> byKind{};
		std::array<std::size_t, 4> byState{};
		for (const auto& item : items) {
			const auto k = static_cast<std::size_t>(item.kind);
			if (k < byKind.size()) {
				++byKind[k];
			}
			const auto s = static_cast<std::size_t>(item.state);
			if (s < byState.size()) {
				++byState[s];
			}
		}

		spdlog::info("[CF] 活跃残骸 {} 个，进食者 {} 个",
			items.size(), FeedingAnimator::Get().ActiveEaters());
		for (std::size_t i = 1; i < byKind.size(); ++i) {
			if (byKind[i] != 0) {
				spdlog::info("[CF]   {} : {}",
					RemainsName(static_cast<RemainsKind>(i)), byKind[i]);
			}
		}
		spdlog::debug("[CF] 状态分布 fresh={} claimed={} eating={} consumed={}",
			byState[0], byState[1], byState[2], byState[3]);
	}
}
