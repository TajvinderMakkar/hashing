#pragma once
// JSON representations of store rows, as sent to the UI.
#include <nlohmann/json.hpp>

#include "hashvault/store.h"

namespace hv {

// FILETIME ticks (UTC) -> Unix epoch milliseconds.
inline int64_t filetime_ticks_to_unix_ms(int64_t ticks) { return (ticks - 116444736000000000LL) / 10000; }

json job_to_json(const JobRow& j);
// Digests and the digests inside `detail` are in display form (TLSH as "T1" + uppercase
// hex; see display_digest). The database keeps lowercase hex.
json item_to_json(const ItemRow& r);
// {"sha256": "...", "tlsh": "..."} with every value in display form.
json display_digests_json(const json& digests);

}  // namespace hv
