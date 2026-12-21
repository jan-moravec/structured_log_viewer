/**
 * @brief A virtual clock that stamps generated log lines with realistic arrival times.
 *
 * The log generator and the benchmarks need lines that arrive like real traffic: in bursts and with a day and night
 * cycle. ArrivalClock produces those times without waiting, so hours of log can be made instantly. The output depends
 * only on the options and on the random generator passed in, so a fixed seed gives the same times every run.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <chrono>
#include <random>

namespace test_common
{

/** @brief The shape of the average arrival rate over a day. */
enum class TrafficProfile
{
    /** @brief A constant rate. */
    Flat,
    /** @brief A sinusoidal day and night cycle that peaks at 14:00 UTC and bottoms out at 02:00 UTC. */
    Daily,
};

/** @brief The settings of an ArrivalClock. */
struct ArrivalClockOptions
{
    /** @brief The first virtual instant. Next returns times strictly after it. */
    std::chrono::system_clock::time_point start;
    /** @brief The average lines per second. For the daily profile this is the mean over a full day. */
    double linesPerSecond = 20.0;
    /** @brief How the rate changes over a day. */
    TrafficProfile profile = TrafficProfile::Daily;
    /** @brief Whether short high-rate bursts occur at random. */
    bool bursts = false;
};

/**
 * @brief A virtual clock that stamps log lines with realistic arrival times.
 *
 * The gaps between lines are exponentially distributed, like a Poisson process. The rate follows the traffic profile
 * and, when enabled, short bursts. No real time passes.
 */
class ArrivalClock
{
public:
    /** @brief Creates a clock positioned at the start time of the options. */
    explicit ArrivalClock(const ArrivalClockOptions &options);

    /**
     * @brief Advances to the next arrival and returns its virtual time.
     * @param rng The random source for the gap and the burst scheduling.
     */
    std::chrono::system_clock::time_point Next(std::mt19937 &rng);

    /** @brief True when the most recent call to Next fell inside a burst. */
    bool InBurst() const noexcept
    {
        return mInBurst;
    }

private:
    double RateAt(double secondsSinceEpoch) const;
    void UpdateBurst(double now, std::mt19937 &rng);

    ArrivalClockOptions mOptions;
    double mNow;
    bool mInBurst = false;
    bool mBurstScheduled = false;
    double mBurstStart = 0.0;
    double mBurstEnd = 0.0;
};

} // namespace test_common
