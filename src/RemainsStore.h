#pragma once

#include "Common.h"

// ---------------------------------------------------------------------------
// Shared, thread-safe store of live remains entities.
//
// This is the ONLY bridge between CarrionManager (producer / despawner) and
// FeedingAnimator (consumer / state machine). Both include this header. Never
// hold a reference across a tick boundary - always re-lock and re-read, since
// the vector may reallocate on spawn/despawn.
// ---------------------------------------------------------------------------

namespace CF
{
	class RemainsStore
	{
	public:
		static RemainsStore& Get();

		/// Locked access. Caller must not keep the reference after the lambda
		/// returns (the vector may be mutated by the other module afterwards).
		void WithLock(std::function<void(std::vector<Remains>&)> a_fn);

		/// Snapshot for read-only scans (e.g. AI target search) to avoid holding
		/// the mutex during engine calls.
		[[nodiscard]] std::vector<Remains> Snapshot() const;

		/// Remove by index in the live vector (used after consumption/feces).
		void Erase(std::size_t a_index);

		/// Add a remains entry.
		void Push(Remains a_remains);

		[[nodiscard]] std::size_t Size() const;

	private:
		RemainsStore() = default;

		mutable std::mutex      m_lock;
		std::vector<Remains>    m_items;
	};
}
