# Haxbrowser on Apple M2

On this 8 GB Mac running macOS 26.5.2, the Cocoa build reached the local test page sooner in all six pairs. The Quartz build had quicker agent interactions in every pair and used about 131 MiB less memory after the three-tab workload. The single-tab memory ranges overlap.

The executables were Haxbrowser 0.3.0 built from the local working tree with the system WKWebView and a source build of WebKitGTK 2.52.4 with GTK 3 and Quartz. Docker was off. Values are medians with the range across six measured launches in parentheses. Lower values are better.

| Operation | Cocoa | Quartz |
|---|---:|---:|
| Launch to readable page | 299 ms (287–344) | 367 ms (355–376) |
| Navigate to readable page | 41.9 ms (41.2–44.2) | 65.5 ms (64.9–66.2) |
| Build DOM and force layout | 33 ms (33–34) | 55 ms (55–56) |
| List tabs | 9.99 ms (9.97–10.01) | 0.10 ms (0.096–0.107) |
| DOM snapshot | 20.0 ms (19.97–20.03) | 3.14 ms (2.97–3.25) |
| Fill, click and verify | 30.1 ms (30.0–30.2) | 4.8 ms (4.7–5.3) |
| Capture screenshot | 160 ms (140–180) | 66.5 ms (66.1–69.9) |
| One tab, physical footprint | 94.3 MiB (86.5–100.6) | 88.8 MiB (88.7–89.0) |
| Three tabs after interactions | 285 MiB (264–308) | 154 MiB (154–155) |

The Cocoa controller processes GIO events on a 10 ms AppKit timer. Tab listing and form latencies cluster around multiples of that interval. An event-driven wakeup is a promising optimization for agent control. It would need a separate test to quantify the effect.

## CPU after launch

In the two seconds starting 400 ms after the page was ready, Cocoa used a median 1.7% of a core and Quartz used 8.5%. After five seconds of settling, a separate ten-second check measured **0.6% for Cocoa and 0.1% for Quartz**. Both were light at rest. The longer check is a single sample per build, so small differences should be interpreted cautiously.

## How to reproduce

Install both Mac builds as described in the [README](../README.md). The tests launch visible windows using the installed command-line executables. They use fresh private profiles, a temporary data directory and the same HTTP server on the loopback interface. Leave the windows alone during the run and avoid starting other WebKit apps.

```sh
python3 tests/benchmark_macos.py --pairs 6 > build/benchmark.jsonl
python3 tests/benchmark_macos.py --idle-only --pairs 0 > build/settled.jsonl
```

The first command runs one warm-up pair, then alternates which browser starts first across six measured pairs. Each line contains the observations from one launch. Drop pair zero for the main comparison. For repeated operations, take each launch’s median first, then take the median across launches. The separate idle check uses a single pair, including pair zero.

- Startup runs from process creation to the controller reading a marker set by the page’s load event. It includes browser startup, initial navigation and controller latency. OS caches were warm.
- Each of five navigations requests a fresh uncached URL and waits for the matching marker. The page separately times building 400 cards and forcing 12 layout passes in an 800 CSS pixel grid. This isolates page work from agent communication. It excludes display compositing.
- Control timings use the Unix socket directly. Each launch lists tabs eight times, takes five DOM snapshots, performs five form sequences and captures three screenshots. A form sequence fills a field, clicks a button and checks the output. Screenshot timing includes PNG capture, transport and Base64 decoding. The default windows produced 2320 × 1306 pixels on Cocoa and 2320 × 1402 pixels on Quartz.
- Memory is the sum of macOS physical footprints for the browser and identified WebKit processes. GTK launches children directly. For Cocoa the test counts new WebKit processes launched by the system during the trial. Another app launching WebKit concurrently could affect the estimate. Samples occur 400 ms after the first page and 400 ms after opening two additional loaded tabs. The second sample also includes memory retained from the earlier captures and form operations.
- CPU time sums the same processes and expresses usage as a percentage of one logical core. The separate idle check waits five seconds before measuring ten seconds with no commands. The shorter two-second sample in the main run can include startup work.

This synthetic workload covers local page and control performance. It does not measure public network latency, video playback, scrolling smoothness, battery life or long browsing sessions.
