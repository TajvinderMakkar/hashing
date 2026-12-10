#include "hashvault/json_views.h"

namespace hv {

json job_to_json(const JobRow& j) {
  auto opt = [](const std::optional<int64_t>& v) { return v ? json(*v) : json(nullptr); };
  return {{"id", j.id},
          {"displayId", j.display_id},
          {"kind", j.kind},
          {"state", j.state},
          {"caseId", opt(j.case_id)},
          {"params", j.params},
          {"createdUtc", j.created_utc},
          {"startedUtc", opt(j.started_utc)},
          {"finishedUtc", opt(j.finished_utc)},
          {"filesTotal", j.files_total},
          {"bytesTotal", j.bytes_total},
          {"filesDone", j.files_done},
          {"bytesDone", j.bytes_done},
          {"filesFailed", j.files_failed},
          {"mismatches", j.mismatches},
          {"device", j.device},
          {"summary", j.summary},
          {"error", j.error}};
}

json display_digests_json(const json& digests) {
  if (!digests.is_object()) return digests;
  json out = json::object();
  for (auto it = digests.begin(); it != digests.end(); ++it)
    out[it.key()] = it.value().is_string() ? json(display_digest(it.key(), it.value().get<std::string>())) : it.value();
  return out;
}

namespace {

// Digests inside an item's detail, in the same display form as the item's own.
json display_detail(json d) {
  if (!d.is_object()) return d;
  if (d.contains("previous") && d["previous"].is_object()) {
    auto& p = d["previous"];
    if (p.contains("algorithm") && p.contains("value") && p["algorithm"].is_string() && p["value"].is_string())
      p["value"] = display_digest(p["algorithm"].get<std::string>(), p["value"].get<std::string>());
  }
  for (const char* side : {"a", "b"})
    if (d.contains(side) && d[side].is_object() && d[side].contains("digests"))
      d[side]["digests"] = display_digests_json(d[side]["digests"]);
  if (d.contains("archive") && d["archive"].is_object() && d["archive"].contains("entries") &&
      d["archive"]["entries"].is_array())
    for (auto& e : d["archive"]["entries"])
      if (e.is_object() && e.contains("digests")) e["digests"] = display_digests_json(e["digests"]);
  return d;
}

}  // namespace

json item_to_json(const ItemRow& r) {
  return {{"id", r.id},
          {"jobId", r.job_id},
          {"seq", r.seq},
          {"kind", r.kind},
          {"path", r.path},
          {"rel", r.rel},
          {"size", r.size ? json(*r.size) : json(nullptr)},
          {"mtimeUtc", r.mtime ? json(filetime_ticks_to_unix_ms(*r.mtime)) : json(nullptr)},
          {"status", r.status},
          {"error", r.error},
          {"cached", r.cached},
          {"seconds", r.seconds},
          {"finishedUtc", r.finished_utc},
          {"digests", display_digests_json(r.digests)},
          {"detail", display_detail(r.detail)},
          {"acknowledgedBy", r.ack_by},
          {"acknowledgedUtc", r.ack_utc ? json(*r.ack_utc) : json(nullptr)}};
}

}  // namespace hv
