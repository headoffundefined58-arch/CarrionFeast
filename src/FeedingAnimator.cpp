#include "PCH.h"

#include "FeedingAnimator.h"

#include "DietTable.h"
#include "RemainsStore.h"
#include "Settings.h"

namespace
{
	// 为什么这些状态放在文件作用域而不是类成员：
	// FeedingAnimator.h 是并行开发的冻结契约，禁止修改。而这些（占用表、扫描节拍、
	// 上一帧时间）纯粹是实现细节，放匿名命名空间既不污染公开接口，也保证单例只有一份。
	//
	// 残骸身份不使用 ObjectRefHandle：残骸在生成/销毁时 handle 槽位可能复用，
	// 而 Snapshot() 是拷贝，跨帧比较 handle 不可靠。spawnedAt 来自 steady_clock
	// （微秒精度），叠加坐标足以在两帧之间稳定识别同一堆残骸。
	struct TargetKey
	{
		double spawnedAt{ 0.0 };
		float  posX{ 0.0f };
		float  posY{ 0.0f };
		float  posZ{ 0.0f };
	};

	[[nodiscard]] TargetKey MakeKey(const CF::Remains& a_remains) noexcept
	{
		return TargetKey{ a_remains.spawnedAt, a_remains.posX, a_remains.posY, a_remains.posZ };
	}

	[[nodiscard]] bool SameKey(const TargetKey& a_lhs, const TargetKey& a_rhs) noexcept
	{
		return a_lhs.spawnedAt == a_rhs.spawnedAt &&
		       a_lhs.posX == a_rhs.posX &&
		       a_lhs.posY == a_rhs.posY &&
		       a_lhs.posZ == a_rhs.posZ;
	}

	struct EaterRecord
	{
		RE::ActorHandle handle{};                 // actor 一律以 handle 保存，取用时判空
		RE::FormID      formID{ 0 };              // 以 FormID 作 map 键，见下方说明
		CF::Diet        diet{ CF::Diet::kNone };
		CF::FeedState   state{ CF::FeedState::kClaimed };
		TargetKey       target{};
		double          claimedAt{ 0.0 };
		double          eatStartedAt{ 0.0 };
	};

	// 为什么键是 FormID 而不是 ActorHandle：NG 的 ActorHandle 未提供 std::hash，
	// 直接做 unordered_map 的键会编译失败。FormID 在进程内唯一、稳定、轻量。
	std::unordered_map<RE::FormID, EaterRecord> g_eaters;

	double g_lastTick{ 0.0 };
	double g_lastScan{ 0.0 };

	constexpr float kMoveSpeed = 200.0f;      // cm/s，MVP 的行走速度
	constexpr float kMaxStepSeconds = 0.1;    // 卡顿后不允许一帧"瞬移"

	[[nodiscard]] RE::Actor* Resolve(const RE::ActorHandle& a_handle) noexcept
	{
		// NG 中 ActorHandle::get() 返回智能指针，再取 .get() 得到裸指针。
		// 与同工程 AnatomicalCombat::Finisher 的写法一致。
		auto ptr = a_handle.get();
		return ptr.get();
	}

	[[nodiscard]] float EatSecondsFor(CF::RemainsKind a_kind, const CF::Settings& a_cfg) noexcept
	{
		switch (a_kind) {
		case CF::RemainsKind::kGore:
			return a_cfg.goreEatSeconds;
		case CF::RemainsKind::kHead:
			return a_cfg.headEatSeconds;
		case CF::RemainsKind::kLimb:
			return a_cfg.limbEatSeconds;
		case CF::RemainsKind::kCorpse:
			return a_cfg.corpseEatSeconds;
		case CF::RemainsKind::kGrass:
		case CF::RemainsKind::kLeaves:
			return a_cfg.plantEatSeconds;
		default:
			return a_cfg.goreEatSeconds;
		}
	}

	/// 杂食动物没有独立的动画配置项，归入肉食事件；其余按食性选。
	[[nodiscard]] std::string_view AnimEventFor(CF::Diet a_diet, const CF::Settings& a_cfg)
	{
		switch (a_diet) {
		case CF::Diet::kCarnivore:
		case CF::Diet::kOmnivore:
			return a_cfg.eatAnimCarnivore;
		case CF::Diet::kScavenger:
			return a_cfg.eatAnimScavenger;
		case CF::Diet::kHerbivore:
			return a_cfg.eatAnimHerbivore;
		default:
			return {};
		}
	}

	void SendAnim(RE::Actor* a_actor, std::string_view a_event) noexcept
	{
		if (!a_actor || a_event.empty()) {
			return;
		}
		try {
			// NG 现行接口是 Actor::NotifyAnimationGraph(std::string_view)；
			// 旧 CommonLibSSE 的 SendAnimationEvent(BSFixedString) 在 NG 已移除。
			a_actor->NotifyAnimationGraph(a_event);
		} catch (...) {
			// 动画发送失败不该打断状态机。
		}
	}

	[[nodiscard]] float DistanceSq(const RE::NiPoint3& a_pos, const CF::Remains& a_remains) noexcept
	{
		const float dx = a_pos.x - a_remains.posX;
		const float dy = a_pos.y - a_remains.posY;
		const float dz = a_pos.z - a_remains.posZ;
		return dx * dx + dy * dy + dz * dz;
	}

	/// 无 AI package 的轻量位移：每帧朝目标走一小步，并把朝向转到目标。
	/// 这样绕开 AI package 与各类 AI overhaul 的冲突；代价是移动不如引擎寻路自然。
	/// 后续若要更真实可替换为 AI package，状态机本身无需改动。
	void StepTowards(RE::Actor* a_actor, const CF::Remains& a_target, float a_dt) noexcept
	{
		if (!a_actor || a_dt <= 0.0f) {
			return;
		}

		const RE::NiPoint3 from = a_actor->GetPosition();
		const float dx = a_target.posX - from.x;
		const float dy = a_target.posY - from.y;
		const float dist = std::sqrt(dx * dx + dy * dy);
		if (dist < 1.0f) {   // 已足够近，避免除零与原地抖动
			return;
		}

		const float step = std::min(kMoveSpeed * a_dt, dist);
		RE::NiPoint3 to = from;
		to.x += dx / dist * step;
		to.y += dy / dist * step;
		// 高度不写入：交给引擎物理，避免 SetPosition 把 actor 拉进地里或悬空。
		try {
			// NG v3.6.0：SetPosition 第二参无默认值，true 表示同步更新角色控制器，
			// 否则引擎下一帧会用旧碰撞体把 actor 拉回原位。
			a_actor->SetPosition(to, true);
			// NG v3.6.0 没有 SetRotation(const NiPoint3&)，只有 SetRotationZ/X(float)。
			// 朝向只需 Z 轴（yaw），X 保持不动。
			a_actor->SetRotationZ(std::atan2(dy, dx));
		} catch (...) {
			// 位置写入失败时本帧跳过，下一帧再试。
		}
	}

	void ReleaseClaim(CF::RemainsStore& a_store, const TargetKey& a_key, bool a_restoreFresh) noexcept
	{
		try {
			a_store.WithLock([&](std::vector<CF::Remains>& a_items) {
				for (auto& r : a_items) {
					if (!SameKey(MakeKey(r), a_key)) {
						continue;
					}
					// kConsumed 的交由 CarrionManager 转粪便，不要在这里改回 Fresh。
					if (r.state == CF::FeedState::kConsumed) {
						break;
					}
					r.eater = RE::ActorHandle{};
					r.eatStartedAt = 0.0;
					if (a_restoreFresh) {
						r.state = CF::FeedState::kFresh;
					}
					break;
				}
			});
		} catch (...) {
		}
	}

	[[nodiscard]] std::size_t Occupancy(const TargetKey& a_key) noexcept
	{
		std::size_t n = 0;
		for (const auto& [id, rec] : g_eaters) {
			(void)id;
			if (SameKey(rec.target, a_key)) {
				++n;
			}
		}
		return n;
	}
}

namespace CF
{
	std::atomic<std::size_t> FeedingAnimator::g_active{ 0 };

	FeedingAnimator& FeedingAnimator::Get()
	{
		static FeedingAnimator instance;
		return instance;
	}

	void FeedingAnimator::Install()
	{
		// 无需注册事件钩子：驱动完全来自 main.cpp 每帧的 Tick(a_now)。
		g_eaters.clear();
		g_lastTick = NowSeconds();
		g_lastScan = 0.0;
		g_active.store(0, std::memory_order_relaxed);
		spdlog::info("[CF] 进食状态机已安装（无 AI package，逐帧驱动）");
	}

	void FeedingAnimator::Tick(double a_now)
	{
		try {
			const auto& cfg = Settings::Get();
			if (!cfg.enabled) {
				return;
			}

			// dt 用于把"速度 cm/s"换算成每帧步长；夹住上限防止卡顿后一帧瞬移。
			const float dt = static_cast<float>(std::clamp(a_now - g_lastTick, 0.0, static_cast<double>(kMaxStepSeconds)));
			g_lastTick = a_now;

			auto& store = RemainsStore::Get();
			auto snapshot = store.Snapshot();

			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				g_active.store(g_eaters.size(), std::memory_order_relaxed);
				return;
			}
			const RE::NiPoint3 playerPos = player->GetPosition();

			// ---- 阶段 1：推进已有食客（每帧，不受 scanInterval 限制）----
			std::vector<RE::FormID> toErase;
			for (auto& [id, rec] : g_eaters) {
				RE::Actor* actor = Resolve(rec.handle);
				if (!actor || actor->IsDead()) {
					SendAnim(actor, "Idle"sv);
					ReleaseClaim(store, rec.target, true);
					toErase.push_back(id);
					continue;
				}

				const auto it = std::find_if(snapshot.begin(), snapshot.end(), [&](const Remains& r) {
					return SameKey(MakeKey(r), rec.target);
				});
				if (it == snapshot.end() || it->kind == RemainsKind::kFeces ||
				    it->state == FeedState::kConsumed) {
					// 目标已消失（被 CarrionManager 清理/转粪便），释放占用。
					SendAnim(actor, "Idle"sv);
					toErase.push_back(id);
					continue;
				}

				const Remains& target = *it;
				const float distSq = DistanceSq(actor->GetPosition(), target);
				const float eatSq = cfg.eatDistance * cfg.eatDistance;

				if (rec.state == FeedState::kClaimed) {
					if (distSq <= eatSq) {
						// 到位：进入进食，记录起始时刻（用 a_now 而非系统时钟，保持可测试性）。
						rec.state = FeedState::kEating;
						rec.eatStartedAt = a_now;
						store.WithLock([&](std::vector<Remains>& a_items) {
							for (auto& r : a_items) {
								if (!SameKey(MakeKey(r), rec.target)) {
									continue;
								}
								r.state = FeedState::kEating;
								r.eatStartedAt = a_now;
								break;
							}
						});
						if (cfg.playEatAnimation) {
							SendAnim(actor, AnimEventFor(rec.diet, cfg));
						}
					} else {
						StepTowards(actor, target, dt);
					}
				} else if (rec.state == FeedState::kEating) {
					const float need = EatSecondsFor(target.kind, cfg);
					if (a_now - rec.eatStartedAt >= static_cast<double>(need)) {
						SendAnim(actor, "Idle"sv);
						// 只把状态标为 kConsumed，不调用 Erase：
						// CarrionManager 要先把残骸换成粪便实体，Erase 必须归它。
						store.WithLock([&](std::vector<Remains>& a_items) {
							for (auto& r : a_items) {
								if (!SameKey(MakeKey(r), rec.target)) {
									continue;
								}
								if (r.state == FeedState::kConsumed) {
									break;
								}
								r.state = FeedState::kConsumed;
								r.eater = RE::ActorHandle{};
								break;
							}
						});
						toErase.push_back(id);
					}
				}
			}
			for (const auto id : toErase) {
				g_eaters.erase(id);
			}

			// ---- 阶段 2：按 cadence 扫描新食客 ----
			if (a_now - g_lastScan < static_cast<double>(cfg.scanIntervalSeconds)) {
				g_active.store(g_eaters.size(), std::memory_order_relaxed);
				return;
			}
			g_lastScan = a_now;

			// 阶段 1 改过 store 里的状态，重新取快照，避免同帧重复认领刚消费的残骸。
			snapshot = store.Snapshot();

			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				g_active.store(g_eaters.size(), std::memory_order_relaxed);
				return;
			}

			// 为什么遍历 highActorHandles 而不是 TESObjectCELL::actorList：
			// 同工程 AnatomicalCombat 已验证该接口；它恰好覆盖玩家附近的"高频"actor，
			// 与 noticeRadius 的语义一致，且比遍历全游戏 actor 便宜得多。
			const float noticeSq = cfg.noticeRadius * cfg.noticeRadius;
			for (auto& handle : lists->highActorHandles) {
				RE::Actor* actor = Resolve(handle);
				if (!actor || actor == player || actor->IsDead()) {
					continue;
				}
				if (g_eaters.find(actor->GetFormID()) != g_eaters.end()) {
					continue;   // 已在 eating/approach 状态
				}

				const RE::NiPoint3 actorPos = actor->GetPosition();
				const float dpx = actorPos.x - playerPos.x;
				const float dpy = actorPos.y - playerPos.y;
				const float dpz = actorPos.z - playerPos.z;
				if (dpx * dpx + dpy * dpy + dpz * dpz > noticeSq) {
					continue;
				}

				const Diet diet = DietTable::Get().Classify(actor);
				if (diet == Diet::kNone) {
					continue;
				}

				// 目标选择：可吃、Fresh、在半径内、未被占满，且离自己最近。
				const Remains* best = nullptr;
				float bestDistSq = noticeSq;
				for (const auto& r : snapshot) {
					if (r.kind == RemainsKind::kFeces || r.state != FeedState::kFresh) {
						continue;
					}
					if (!DietTable::Get().CanEat(diet, r.kind)) {
						continue;
					}
					const float d2 = DistanceSq(actorPos, r);
					if (d2 > bestDistSq) {
						continue;
					}
					const auto cap = static_cast<std::size_t>(std::max(1, cfg.maxEatersPerRemains));
					if (Occupancy(MakeKey(r)) >= cap) {
						continue;
					}
					bestDistSq = d2;
					best = &r;
				}
				if (!best) {
					continue;
				}

				const TargetKey key = MakeKey(*best);
				const RE::ActorHandle actorHandle = RE::ActorHandle(actor);
				store.WithLock([&](std::vector<Remains>& a_items) {
					for (auto& r : a_items) {
						if (!SameKey(MakeKey(r), key)) {
							continue;
						}
						if (r.state != FeedState::kFresh) {
							break;   // 被别的模块抢先改了，放弃本次认领
						}
						r.state = FeedState::kClaimed;
						r.eater = actorHandle;
						r.eatStartedAt = 0.0;
						break;
					}
				});

				EaterRecord rec;
				rec.handle = actorHandle;
				rec.formID = actor->GetFormID();
				rec.diet = diet;
				rec.state = FeedState::kClaimed;
				rec.target = key;
				rec.claimedAt = a_now;
				g_eaters[rec.formID] = rec;
			}

			g_active.store(g_eaters.size(), std::memory_order_relaxed);
		} catch (...) {
			// Tick 是主线程回调：任何异常都不许逃出，否则会连带卸载整个 SKSE 插件。
			try {
				spdlog::error("[CF] FeedingAnimator::Tick 出现异常，已吞掉以保护主线程");
			} catch (...) {
			}
		}
	}

	void FeedingAnimator::Reset()
	{
		try {
			auto& store = RemainsStore::Get();
			for (const auto& [id, rec] : g_eaters) {
				(void)id;
				SendAnim(Resolve(rec.handle), "Idle"sv);
				ReleaseClaim(store, rec.target, true);
			}
			g_eaters.clear();
			g_lastTick = NowSeconds();
			g_lastScan = 0.0;
			g_active.store(0, std::memory_order_relaxed);
		} catch (...) {
			try {
				spdlog::error("[CF] FeedingAnimator::Reset 出现异常");
			} catch (...) {
			}
		}
	}
}
