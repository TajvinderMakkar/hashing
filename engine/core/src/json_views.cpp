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
          {"digests", r.digests},
          {"detail", r.detail},
          {"acknowledgedBy", r.ack_by},
          {"acknowledgedUtc", r.ack_utc ? json(*r.ack_utc) : json(nullptr)}};
}

}  // namespace hv
