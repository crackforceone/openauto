#include <atomic>
#include <chrono>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>
#include "OpenautoLog.hpp"
#include "openauto/ResumeTiming.hpp"

namespace openauto
{
namespace resume
{

namespace
{

using Clock = std::chrono::steady_clock;

std::mutex mutex_;
std::atomic<bool> active_{false};
Clock::time_point start_;
std::vector<std::pair<std::string, long long>> stages_;
std::function<bool()> gate_;

long long sinceStartLocked()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_).count();
}

bool reachedLocked(const std::string& stage)
{
    for(const auto& s : stages_)
    {
        if(s.first == stage)
        {
            return true;
        }
    }
    return false;
}

void finishLocked(const std::string& reason)
{
    if(!active_)
    {
        return;
    }
    active_ = false;

    std::ostringstream summary;
    summary << "[Resume] summary (" << reason << ", total " << sinceStartLocked() << " ms):";
    long long previous = 0;
    for(const auto& s : stages_)
    {
        summary << " | +" << s.second << " " << s.first << " (+" << (s.second - previous) << ")";
        previous = s.second;
    }
    OPENAUTO_LOG(info) << summary.str();
}

}

void begin()
{
    std::lock_guard<std::mutex> lock(mutex_);
    finishLocked("interrupted by a new resume");
    start_ = Clock::now();
    stages_.clear();
    active_ = true;
}

void mark(const std::string& stage)
{
    if(!active_)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if(!active_ || reachedLocked(stage))
    {
        return;
    }

    const auto ms = sinceStartLocked();
    stages_.emplace_back(stage, ms);
    OPENAUTO_LOG(info) << "[Resume] +" << ms << " ms: " << stage;

    if(stage == kFirstVideoFrame)
    {
        finishLocked("Android Auto is back");
    }
}

bool reached(const std::string& stage)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return reachedLocked(stage);
}

bool active()
{
    return active_;
}

long long elapsedMs()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return active_ ? sinceStartLocked() : -1;
}

void finish(const std::string& reason)
{
    std::lock_guard<std::mutex> lock(mutex_);
    finishLocked(reason);
}

void setSocketInfoGate(std::function<bool()> gate)
{
    std::lock_guard<std::mutex> lock(mutex_);
    gate_ = std::move(gate);
}

bool socketInfoAllowed()
{
    std::function<bool()> gate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!active_ || !gate_)
        {
            return true;
        }
        gate = gate_;
    }
    return gate();
}

}
}
