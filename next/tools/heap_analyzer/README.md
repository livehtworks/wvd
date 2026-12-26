# Heap Snapshot Analysis

Developer-only x64 Windows tool. It does not link into automationd or control devices.
Microsoft TraceProcessor 1.12.10 is pinned by `packages.lock.json`. HeapSnapshots is a
buffered SDK data source, not a streaming or constant-memory implementation.

```powershell
python next/tools/build.py --heap-analyzer
next/tools/export_memory_stacks.ps1 -EvidenceRoot <evidence> -PdbPath <matching-pdb>
```

Use `-Mode inspect-incomplete` explicitly for a historical incomplete capture.
The input receipt, profiles and ETL remain unchanged. The wrapper records the
input hash, EXE/PDB GUID/Age/hash, tool hashes, SDK version and budget before work.
The analyzer checks one process instance and pointer width and binds each snapshot
by its actual timestamp, not by its ordinal position in a list. Missing SDK create
time remains unknown; only actual OS before/after capture evidence can supplement it.

The build entry sets child-only TEMP/TMP, npm, .NET/NuGet and SymCache locations
from `next/tools/tool-paths.json`; user and system environment settings stay unchanged.
`next/Directory.Build.props` places .NET intermediates and binaries under
`next/build/dotnet/obj/<project>/` and `next/build/dotnet/bin/<project>/`.
The default analyzer is `next/build/dotnet/bin/HeapAnalyzer/Release/net8.0/HeapAnalyzer.exe`.

Defaults: 120 seconds, 1024 MiB private commit, 128 MiB output, system commit below
98%. Windows Job Object enforces the analyzer commit limit before ETL reading;
the parent observes process memory/system pressure and terminates its own child on
error, cancellation or timeout. Managed files use a UTF-8 byte-bounded writer and
publish their final names only after successful close. Native symbol-cache writes
are additionally watched by the parent; that directory watcher is not a disk quota.
Budget errors preserve `.partial` files and failed receipts, never widen limits.

Outputs:

- `heap-outstanding-by-stack.csv`: complete leaf allocation totals per snapshot/stack.
- `heap-delta-by-stack.csv`: signed, conserved changes, including negative and zero rows.
- `stack-dictionary.jsonl`: full address identity and one text rendering per distinct stack.
- `snapshot-map.json`: process instance, pointer width, actual timestamp and capture phase.
- `trace-integrity.json`: final SDK ETL completion/loss statistics.
- `missing-symbol-coverage.csv`: per-module byte/block coverage; rows are non-additive.
- `analysis-receipt.json`: analysis completion, separate capture/comparison/attribution status.

The current wrapper analyzes heap snapshots only. Recorded VirtualAlloc events are
not interpreted or added to heap bytes. A successful file parse is not a successful
business comparison, and a stack delta does not prove continuous lifetime of an
individual address. The current wrapper accepts one pair of verified
`worker_joined_1/2` endpoints, or one pair of verified
`batch_payloads_released_1/2` endpoints; it rejects mixed release scopes. Joined
endpoints must pass `Assert-MeasurementPair`: the same process creation identity,
controller, configuration and release scope, consecutive round/sequence numbers,
different run IDs, and increasing monotonic time. Each joined snapshot also needs
the held measurement and matching acknowledgement before and after capture.
`worker_joined` is not renamed to `batch_payloads_released`. Background, partial
and legacy unverified boundaries cannot authorize comparison. The analyzer's
`analysis_complete` does not replace the wrapper's `comparison_eligible` decision.

Focused checks use a fresh direct child of `next/.local/tmp/` for `test_event_page_copy`,
`heap_fixture`, `verify_heap_capture.ps1`, `verify_trace_guards.ps1`, and the
`analyzer_budget` project. Capture of the fixture requires administrator rights;
it never enables snapshots for the game/tool process. No full game loop is needed.
