#include "preview_rules.h"

namespace custom::logic {

void PreviewTiming::onBegin(double durationMs)
{
    beginMs = durationMs;
    firstTickMs = 0.0;
    lastTickMs = 0.0;
    sumTickMs = 0.0;
    maxTickMs = 0.0;
    listNotifyCount = 1;
}

void PreviewTiming::onTick(double startMs, double endMs)
{
    const double dt = endMs - startMs;
    if (firstTickMs == 0.0) firstTickMs = endMs;
    lastTickMs = endMs;
    sumTickMs += dt;
    if (dt > maxTickMs) maxTickMs = dt;
}

double PreviewTiming::spanMs() const
{
    return (lastTickMs > firstTickMs) ? (lastTickMs - firstTickMs) : 0.0;
}

double PreviewTiming::rateHz(uint64_t ticks) const
{
    const double span = spanMs();
    return (ticks >= 2 && span > 0.0) ? ((static_cast<double>(ticks - 1) * 1000.0) / span) : 0.0;
}

double PreviewTiming::avgMs(uint64_t ticks) const
{
    return ticks ? (sumTickMs / static_cast<double>(ticks)) : 0.0;
}

} // namespace custom::logic
