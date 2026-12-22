#include "PCH.h"

#include "DeathWatcher.h"

#include "CarrionManager.h"
#include "DietTable.h"
#include "Settings.h"

#include <array>
#include <mutex>

namespace
{
	// TESDeathEvent.actorKiller 在引擎里并非总被填充（落石、魔法、脚本击杀
	// 经常为空），所以额外缓存最近的命中，作为凶手归属的兜底。
	struct RecentHit
	{
		RE::FormID        target{};
		RE::ActorHandle   attacker{};
		double            at{ 0.0 };
	};

	constexpr std::size_t kMaxRecentHits = 32;
	constexpr double      kHitCreditSeconds = 5.0;

	using HitBuffer = std::array<RecentHit, kMaxRecentHits>;

	HitBuffer   g_recentHits{};
	std::size_t g_nextHit{ 0 };
	std::mutex  g_hitMutex;

	void RecordHit(RE::FormID a_target, RE::ActorHandle a_attacker) noexcept
	{
		try {
			std::lock_guard lock(g_hitMutex);
			g_recentHits[g_nextHit] = RecentHit{ a_target, a_attacker, CF::NowSeconds() };
			g_nextHit = (g_nextHit + 1) % kMaxRecentHits;
		} catch (...) {
			// 归属缓存失败不应影响击杀主流程。
		}
	}

	[[nodiscard]] RE::ActorHandle FindRecentAttacker(RE::FormID a_target) noexcept
	{
		try {
			const double now = CF::NowSeconds();
			std::lock_guard lock(g_hitMutex);
			// 倒序找最近一次命中；超出窗口的记录自然失效。
			for (std::size_t i = 0; i < kMaxRecentHits; ++i) {
				const auto& hit = g_recentHits[(g_nextHit + kMaxRecentHits - 1 - i) % kMaxRecentHits];
				if (hit.target == a_target && now - hit.at <= kHitCreditSeconds) {
					return hit.attacker;
				}
			}
		} catch (...) {
			// 查不到就留空，交给下游按“无人击杀”处理。
		}
		return {};
	}

	[[nodiscard]] const RE::TESRace* GetRace(const RE::Actor* a_actor) noexcept
	{
		if (!a_actor) {
			return nullptr;
		}
		// GetActorBase()->GetRace() 是本机已验证工程（AnatomicalCombat）的
		// 写法；Actor::GetRace() 作为兜底。
		auto* base = a_actor->GetActorBase();
		const auto* race = base ? base->GetRace() : nullptr;
		return race ? race : a_actor->GetRace();
	}

	// TESDeathEvent 的 actorDying/actorKiller 类型是 NiPointer<TESObjectREFR>
	// （NG v3.6.0 头文件核实），不是 NiPointer<Actor>。必须经 As<Actor>() 转型，
	// 直接把 .get() 当 Actor* 用会编译失败或运行期读到错误的虚表。
	[[nodiscard]] RE::Actor* AsActor(const RE::NiPointer<RE::TESObjectREFR>& a_ref) noexcept
	{
		return a_ref ? a_ref->As<RE::Actor>() : nullptr;
	}

	/// 一个 sink 同时收死亡与命中：命中只用于补 killer，死亡才是主事件。
	/// 两个基类都是 BSTEventSink 特化，注册时必须 static_cast 消歧义
	/// （否则 AddEventSink<T> 的模板推导会失败）。
	class DeathSink final :
		public RE::BSTEventSink<RE::TESDeathEvent>,
		public RE::BSTEventSink<RE::TESHitEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(
			const RE::TESDeathEvent* a_event,
			RE::BSTEventSource<RE::TESDeathEvent>*) override
		{
			// sink 里的异常会穿进引擎的事件派发循环，直接崩游戏：
			// 整个函数体必须被 catch 包住，且任何路径都返回 kContinue。
			try {
				if (!a_event || !a_event->dead || !a_event->actorDying) {
					return RE::BSEventNotifyControl::kContinue;
				}

				auto* victim = AsActor(a_event->actorDying);
				if (!victim) {
					return RE::BSEventNotifyControl::kContinue;
				}

				CF::KillInfo info{};
				info.victim = victim->GetHandle();
				info.at = CF::NowSeconds();

				const auto pos = victim->GetPosition();
				info.posX = pos.x;
				info.posY = pos.y;
				info.posZ = pos.z;

				// v3.6.0 的 TESDeathEvent 确实带 actorKiller；字段为空时
				// 依次退回死者自身记录的 killer 和最近的命中（脚本/环境击杀常见）。
				auto* killer = AsActor(a_event->actorKiller);
				if (!killer) {
					killer = victim->GetKiller();
				}
				info.killer = killer && killer != victim ?
				                  killer->GetHandle() :
				                  FindRecentAttacker(victim->GetFormID());

				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					info.player = player->GetHandle();
				}

				// TESRace 没有 IsHumanoid()（v3.6.0 头文件核实过），
				// ActorTypeNPC 是唯一可靠的人形标记。
				const auto* race = GetRace(victim);
				info.victimHumanoid = race && race->HasKeywordString("ActorTypeNPC"sv);

				// 猎物 = 动物且不是掠食者；掠食者判定复用 DietTable 的
				// 种族/关键词规则，避免两处判定漂移。
				if (race && race->HasKeywordString("ActorTypeAnimal"sv)) {
					info.victimIsPrey = !CF::DietTable::Get().IsPredator(victim);
				}

				if (CF::Settings::Get().verbose > 0) {
					spdlog::debug(
						"[DW] kill victim={:08X} killer={:08X} humanoid={} prey={} pos=({:.0f},{:.0f},{:.0f})",
						victim->GetFormID(),
						killer ? killer->GetFormID() : 0,
						info.victimHumanoid,
						info.victimIsPrey,
						info.posX, info.posY, info.posZ);
				}

				CF::CarrionManager::Get().OnKill(info);
			} catch (...) {
				spdlog::error("[DW] 死亡事件处理异常 - 已吞掉");
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(
			const RE::TESHitEvent* a_event,
			RE::BSTEventSource<RE::TESHitEvent>*) override
		{
			try {
				if (a_event && a_event->target && a_event->cause) {
					// TESHitEvent.cause 是 NiPointer<TESObjectREFR>，不保证是 Actor；
					// 只有成功转成 Actor 的攻击才值得记入击杀归属缓存。
					auto* attacker = a_event->cause->As<RE::Actor>();
					if (attacker) {
						RecordHit(a_event->target->GetFormID(), attacker->GetHandle());
					}
				}
			} catch (...) {
				spdlog::error("[DW] 命中事件处理异常 - 已吞掉");
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	// 函数内静态：构造发生在 Install() 里，static 初始化阶段不碰引擎。
	DeathSink& GetSink() noexcept
	{
		static DeathSink sink;
		return sink;
	}
}

namespace CF
{
	DeathWatcher& DeathWatcher::Get()
	{
		static DeathWatcher instance;
		return instance;
	}

	void DeathWatcher::Install()
	{
		// 重复调用不得重复注册，否则一次死亡会生成两份尸体堆。
		static std::atomic<bool> installed{ false };
		if (installed.exchange(true, std::memory_order_relaxed)) {
			return;
		}

		try {
			auto* holder = RE::ScriptEventSourceHolder::GetSingleton();
			if (!holder) {
				spdlog::error("[DW] ScriptEventSourceHolder 不可用 - 死亡监听未注册");
				return;
			}

			auto& sink = GetSink();
			holder->AddEventSink(static_cast<RE::BSTEventSink<RE::TESDeathEvent>*>(&sink));
			holder->AddEventSink(static_cast<RE::BSTEventSink<RE::TESHitEvent>*>(&sink));
			spdlog::info("[DW] 死亡/命中事件监听已注册");
		} catch (...) {
			spdlog::error("[DW] 注册事件监听异常");
		}
	}
}
