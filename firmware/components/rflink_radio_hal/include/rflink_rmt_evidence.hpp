#pragma once
#include <cstdint>

namespace rflink {
// Exact completion-local provenance, not estimated RF start/end timing.
// Epoch changes after known loss/saturation/rearm failure and on a new start.
// Normal RMT completion/rearm is not proof of continuous RF coverage.
struct RmtCaptureMeta {
  uint64_t completion_us=0;
  uint32_t epoch=0;
  uint32_t callback_sequence=0; // Boot-local callback count (wraps at 32 bits).
};
static_assert(sizeof(RmtCaptureMeta)==16);
} // namespace rflink
