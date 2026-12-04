#ifndef KYTY_COMMON_THREADS_H_
#define KYTY_COMMON_THREADS_H_

#include "common/common.h"

#include <string>

#if KYTY_PLATFORM != KYTY_PLATFORM_WINDOWS
#include <condition_variable>
#include <mutex>
#endif

namespace Common {

// Call on the main thread before starting other threads.
void InitializeThreads();

namespace Thread {

void SleepMicro(uint32_t micros);
void SleepNano(uint64_t nanos);
// How late a sleep can wake where the host's timer runs on whole ticks of half a millisecond or more (1 ms on the Xbox): the tick.
// 0 where sleeps wake on time (a PC's high-resolution timers, other systems).
uint64_t CoarseTimerTickNs();
bool IsMainThread();
// The calling thread's name, as debuggers and the overlay's busiest threads show it (Linux keeps 15 characters).
void SetCurrentName(const std::string& name);
// The UWP app: above the game's threads, for the emulator's threads they wait on. Elsewhere it does nothing.
void RaiseCurrentPriority();
// The Xbox: the calling thread runs on the GPU thread's own core (ReserveCoreForCurrentThread) while the GPU thread waits, as it does
// for the pipelines built before a game starts; false where no such core is reserved. ReturnReservedCore puts the thread back.
bool BorrowReservedCore();
void ReturnReservedCore();
// Unique per thread; never reused by another thread.
int GetThreadIdUnique();
// Gives the calling thread the host's top-ranked physical core, which other emulator threads
// leave (on the Xbox the last of the app's three cores). Returns the lowest logical processor it
// reserves, or -1 when no core is reserved.
int ReserveCoreForCurrentThread();
#ifdef __linux__
// Gives the calling thread the affinity the process started with, which exec keeps.
void RestoreProcessAffinity();
#endif

} // namespace Thread

// Recursive.
class Mutex {
public:
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	Mutex();
	~Mutex();

	void Lock();
	void Unlock();
	// Whether the lock was free and is now held (the D3D12 pipeline cache's statistics, read by the app's UI).
	bool TryLock();

	KYTY_CLASS_NO_COPY(Mutex);

private:
	// A CRITICAL_SECTION.
	alignas(8) unsigned char m_cs[40];
#else
	void Lock() { m_mutex.lock(); }
	void Unlock() { m_mutex.unlock(); }
	bool TryLock() { return m_mutex.try_lock(); }

private:
	std::recursive_mutex m_mutex;
#endif

	friend class CondVar;
};

class CondVar {
public:
	CondVar() = default;

	void Wait(Mutex* mutex);
	bool WaitFor(Mutex* mutex, uint32_t micros);
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	void Signal();
	void SignalAll();
#else
	void Signal() { m_cv.notify_one(); }
	void SignalAll() { m_cv.notify_all(); }
#endif

	KYTY_CLASS_NO_COPY(CondVar);

private:
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	// A CONDITION_VARIABLE, whose initial state is zero.
	void* m_cv = nullptr;
#else
	std::condition_variable_any m_cv;
#endif
};

class LockGuard {
public:
	using mutex_type = Mutex;

	// NOLINTNEXTLINE(google-runtime-references)
	explicit LockGuard(mutex_type& m): m_mutex(m) { m_mutex.Lock(); }

	~LockGuard() { m_mutex.Unlock(); }

	KYTY_CLASS_NO_COPY(LockGuard);

private:
	mutex_type& m_mutex;
};

} // namespace Common

#endif /* KYTY_COMMON_THREADS_H_ */
