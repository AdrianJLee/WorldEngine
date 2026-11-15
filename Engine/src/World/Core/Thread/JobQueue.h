#pragma once


namespace World
{
	struct JobDecl;

	class JobQueue
	{
	public:
		JobQueue();
		~JobQueue();

		bool Push(JobDecl& job);

		bool Pop(JobDecl& outJob);

		bool Steal(JobDecl& outJob);

		int64_t Size() const { return m_Bottom.load(std::memory_order_relaxed) - m_Top.load(std::memory_order_relaxed); }
	public:

		static const uint32_t CAPACITY = 4096;
	private:
		JobDecl* m_Jobs;

		std::atomic<int64_t> m_Top { 0 };

		std::atomic<int64_t> m_Bottom { 0 };
	};
}
