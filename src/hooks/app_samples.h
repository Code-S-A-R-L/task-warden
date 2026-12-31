// Made-up events, so that the Events page has something on it in a picture of it.
#pragma once

#include "core/etw.h"
#include "core/process.h"

namespace app::hooks {

std::vector<tw::TraceEvent> sampleEvents(const tw::Snapshot& snap);

}   // namespace app::hooks
