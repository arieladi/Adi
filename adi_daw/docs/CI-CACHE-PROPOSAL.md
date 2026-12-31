# Proposal for a compiler cache on hosted CI runners

No cache is enabled by this proposal. Try the hardened Clang and double-precision
Linux jobs first, once the Mac queue no longer determines the finish time.

## Trust boundary

* Use [read-only cache access](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching#controlling-cache-access-with-cache-mode)
  by default. Keep fork builds outside the pilot. Use a separate restore step
  on eligible jobs. Pin the actions to reviewed commit IDs.
* Only a push to `refs/heads/main` in this repository can enter the write job.
  Require successful builds and actual full test results for the cached variant.
  Reject skipped, cancelled, partial and reused results. Never publish a pull
  request's files, even after a merge. No privileged pull request trigger.
* Cache only compiler objects. Keep binaries, test output, tokens and private
  data outside the cache. Partition keys by OS, architecture, compiler content,
  build flags, library hardening, sample precision, dependency pins and format
  version. Use an immutable suffix for each published main revision. Restore
  older entries only within that partition. Enforce compiler dependency checks.
* A miss builds normally. A hit still links and runs the full suite. Retain
  regular cold builds and compare test inventories and results.

## What to measure

In [run 52534367334](https://github.com/arieladi/Adi/actions/runs/52534367334)
the two builds took 1,897 and 2,119 seconds. Subtracting the sum of observed
test link durations divided by four workers leaves roughly 1,305 and 915 seconds
respectively, including other build overhead. At 60% of that work avoided and
90 seconds of transfer overhead, the estimated savings are 11.6 and 7.7 minutes
per warm job. These are assumptions. The two jobs run concurrently, and the
next slowest job limits the gain for the whole round. Budget zero on a cold run.

Compare at least two cold and two warm runs on comparable edits. Record time
to restore and publish, bytes, compiler hit rate, build and test durations,
runner queue time and final gate time. Disable the trial if results diverge,
transfers outweigh savings, or an untrusted job can write a main entry.
