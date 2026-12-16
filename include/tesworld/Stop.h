#pragma once

#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_for_each.h>
#include <oneapi/tbb/task_group.h>

#include <stdexcept>
#include <stop_token>
#include <utility>

// Stopping work from another thread. What asks (a window's button) requests a stop of a std::stop_source; that call itself
// cancels the parallel loops running under its token, and the graph they're part of, so no body has to look whether it
// should go on. A loop that was stopped throws Stopped: nothing after it sees its half-done results.
namespace tesworld::jobs
{
	class Stopped : public std::runtime_error
	{
	public:
		Stopped() : std::runtime_error("cancelled") {}
	};

	namespace detail
	{
		inline thread_local const std::stop_token* currentStop{ nullptr };
	}

	// What this thread works under; loops hand it on to the threads that run them.
	[[nodiscard]] inline std::stop_token CurrentStop() { return detail::currentStop ? *detail::currentStop : std::stop_token(); }
	inline void ThrowIfStopped()
	{
		if (detail::currentStop && detail::currentStop->stop_requested()) throw Stopped();
	}

	// a_token is this thread's until the scope ends, and must live as long.
	class StopScope
	{
	public:
		explicit StopScope(const std::stop_token& a_token) : _outer(std::exchange(detail::currentStop, &a_token)) {}
		explicit StopScope(std::stop_token&&) = delete;
		~StopScope() { detail::currentStop = _outer; }
		StopScope(const StopScope&) = delete;
		StopScope& operator=(const StopScope&) = delete;

	private:
		const std::stop_token* _outer;
	};

	namespace detail
	{
		// a_loop: runs a TBB algorithm in the context it's given. Contexts aren't left to TBB's own nesting, which a loop in
		// another arena isn't part of.
		template <class Loop>
		void Stoppable(const std::stop_token& a_token, Loop&& a_loop)
		{
			if (a_token.stop_requested()) throw Stopped();
			oneapi::tbb::task_group_context context;
			{
				const std::stop_callback cancel(a_token, [&context] { context.cancel_group_execution(); });
				a_loop(context);
			}
			if (a_token.stop_requested()) throw Stopped();
		}
	}

	// oneapi::tbb::parallel_for and parallel_for_each, stopped with the thread's token.
	template <class Index, class Body>
	void ParallelFor(Index a_first, Index a_last, Index a_step, const Body& a_body)
	{
		const auto token = CurrentStop();
		detail::Stoppable(token, [&](auto& a_context) {
			oneapi::tbb::parallel_for(a_first, a_last, a_step, [&](Index a_index) {
				const StopScope scope(token);
				a_body(a_index);
			}, a_context);
		});
	}
	template <class Index, class Body>
	void ParallelFor(Index a_first, Index a_last, const Body& a_body)
	{
		ParallelFor(a_first, a_last, Index{ 1 }, a_body);
	}
	template <class Range, class Body>
	void ParallelFor(const Range& a_range, const Body& a_body)
	{
		const auto token = CurrentStop();
		detail::Stoppable(token, [&](auto& a_context) {
			oneapi::tbb::parallel_for(a_range, [&](const Range& a_part) {
				const StopScope scope(token);
				a_body(a_part);
			}, a_context);
		});
	}
	template <class Iterator, class Body>
	void ParallelForEach(Iterator a_first, Iterator a_last, const Body& a_body)
	{
		const auto token = CurrentStop();
		detail::Stoppable(token, [&](auto& a_context) {
			oneapi::tbb::parallel_for_each(a_first, a_last, [&](auto&& a_item) {
				const StopScope scope(token);
				a_body(std::forward<decltype(a_item)>(a_item));
			}, a_context);
		});
	}
}
