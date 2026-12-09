<p align="right">
  <a href="task-breakdown.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# Task Breakdown

P1.1-P1.10 are implemented and covered by host tests. The device test on 2026-10-31 covered
flashing, provisioning, joining the submitted network and every long-press menu page. Six
provisioning items remain unmeasured: hotspot visibility and the system "no internet" prompt on a
second phone platform, the new latitude/longitude and place fields taking effect, the two AP
events observed separately, the heap watermark at four points while the AP is up, the five-minute
timeout handing the radio back, and resource recovery after ten entry/exit cycles. P2.0 config,
the P2.1 bounded response buffer and `net_http` transport, P2.2 field extraction, the P2.3
Open-Meteo decision, the P2.4 weather page and the P2.7 offline snapshot are implemented with host
tests. P2.5 and P2.6 (endpoint health, mDNS) have not started, and neither the weather path nor
the new provisioning fields have been measured on hardware. P5 (the AMD Radeon Cloud usage page)
is in progress: P5.1 through P5.6 are implemented with host tests and merged into
`feature/my-custom`; only P5.7, the device measurement, remains. Usage is not persisted to
NVS, see the decision note at the end of section 7. It is ordered
before P3, see section 10. P3 (stock quotes) is in progress: the data source is settled on
Tencent quotes (2026-11-17, see section 9); P3.1 through P3.3 (watchlist, provider decision,
quote parser) are implemented with host tests, while P3.4 (polling scheduler) and P3.5
(quote page) are in progress and pending integration. P6 (the Volcengine Agent Plan and account
balance page) is implemented: the API contracts are recorded in `project-plan.md` section 4.6
(2026-12-03), P6.1 through P6.6 are merged into `feature/my-custom` with host tests and a passing
firmware build, and only P6.7 (device measurement) remains. This file decomposes the
phases in `project-plan.md` into atomic tasks with verifiable acceptance criteria, so that each
task can be taken on a topic branch and reviewed on its own.

## 1. Rules that apply to every task

- One topic branch per task, cut from `feature/my-custom`, merged back with `--no-ff`.
- Pure logic (state machines, scheduling, layout math, parsing decisions) is separated from
  ESP-IDF and LVGL so host tests can cover it. A task that adds such logic without a host test
  is incomplete.
- `./tools/validate.sh --static` must pass before every commit.
- Delivery report keeps four lines apart: Build, Host tests, Device tests, Unverified.
- Concrete numbers still to be decided (heap watermark, poll intervals) are recorded when the
  task lands, not guessed in advance.

## 2. P0: environment baseline (done)

| Task | State | Evidence |
| --- | --- | --- |
| Install ESP-IDF 5.5.3 | done | `. export.sh && idf.py --version` reports `ESP-IDF v5.5.3-dirty`, see `development-environment.md` |
| Install repository skills | done | `python3 tools/install_passport_skills.py --check` reports all five readable |
| Static gate on untouched baseline | done | `./tools/validate.sh --static` passes |
| Firmware build on untouched baseline | done | CI `Firmware checks` (workflow_dispatch on `feature/my-custom`) passes, merged-image verification included |

P0 is complete. The baseline build went green before any application code, so later build
failures can be attributed to our changes. The development machine has no ESP-IDF, so builds
go through CI's `firmware-checks.yml`; `./tools/validate.sh --firmware` only applies where a
local toolchain exists.

## 3. P1: Wi-Fi profile manager

| ID | Task | Acceptance |
| --- | --- | --- |
| P1.1 | Define the profile record and NVS schema: name, ssid, password, active index | Schema documented in a header comment; round-trip unit test on the host with a stub key-value store |
| P1.2 | Profile store module, host-testable, no ESP-IDF calls in the logic layer | Add, update, delete, list, select-active all covered by host tests |
| P1.3 | Boot connection state machine: try active, then iterate with per-profile timeout, then provisioning state | Host tests cover all-success, mid-list success, all-fail, and timeout paths |
| P1.4 | Disconnect handling: re-run the full iteration instead of retrying the last SSID | Host test for the transition; device behaviour listed as Unverified until measured |
| P1.5 | Wi-Fi worker task wiring to the real ESP-IDF APIs | Build passes; runtime reading of free heap and largest free block recorded |
| P1.6 | Provisioning path decision: **SoftAP** (on-board hotspot plus a web form), no Bluetooth and no companion mini-program | Done; decision recorded in `project-plan.md` section 4.1, implementation split into P1.9 and P1.10 |
| P1.7 | Status page UI, redesigned rather than copied from a demo | Own layout and key handling described in the delivery report; screen result marked Unverified until seen on the device |
| P1.8 | Preset credential seeding: `main/app_config.local.h` (commit the ignore entry before the file exists) with the `__has_include` fallback in `main/app_config.c`; `wifi_presets` keeps only the seeding behaviour; `add` then `save` when the store is empty | Five host cases: empty-store seeding, non-empty store untouched, zero presets writing no key at all, invalid entries skipped one by one, and a failed save kept in RAM that recovers on the next boot; CI firmware carries no presets |
| P1.9 | SoftAP provisioning service: open hotspot, minimal HTTP form, save then reboot | Form accepts input; malformed input gets an error page and writes nothing; a successful save answers before rebooting; no APSTA pre-check, so a wrong password shows up on the status page after the reboot; no captive portal. Device result Unverified until measured |
| P1.10 | Mode switch and entry point between provisioning and networking: hold UP on the status page to start provisioning, leave with a long press on OK or after five idle minutes, then restore the service | No residue after the switch (driver, netif and event handlers all unregistered); entry gesture and timeout exit described in the delivery report |

Notes: the state machine from P1.3 is the piece upstream policy most wants under host test.
Provisioning (P1.6) is deliberately separated because provisioning and networking are two
mutually exclusive Wi-Fi modes. With SoftAP chosen, implementation no longer pulls in the BLE
stack, but it does pull in AP, DHCP and an HTTP server, so memory stays the main risk in that
slice (see `project-plan.md` sections 7 and 9, item 6).

## 4. P2: network client, weather, endpoint health

| ID | Task | Acceptance |
| --- | --- | --- |
| P2.0 | Compile-time config: `app_config.local.h` (Wi-Fi presets with coordinates and place, quote watchlist) plus the built-in eight symbols | Without a local file presets are empty and the watchlist falls back to the eight defaults; contract tests pass; boot self-check logs each invalid item (fields, coordinates, place, duplicates, count limits) |
| P2.1 | Bounded HTTP client wrapper: static buffer, timeout, no heap allocation per request | Host tests for buffer boundaries and truncation handling; a 2xx response declaring a non-JSON Content-Type is a failure; request path is device-only and marked Unverified |
| P2.2 | Minimal JSON extraction for known-shape responses | Host tests using captured sample payloads; no dynamic tree, no unbounded recursion |
| P2.3 | Weather provider decision, recorded with evidence | Provider, endpoint, key handling and rate limit documented; unverified parts listed |
| P2.4 | Weather page with timestamp and stale marker | Own UI; old data kept with its timestamp when the request fails; temperature +/-100 C and weather code 0-99, out-of-range is a parse failure |
| P2.5 | Endpoint health checks over ICMP for a user-editable list | List persisted in NVS; host test for schedule logic |
| P2.6 | mDNS browsing with unicast fallback | Fallback path documented; device result Unverified |
| P2.7 | Offline snapshot persistence | Snapshot written on content change or every 30 minutes; boot with a stale snapshot shows its saved time and the offline marker |

Progress: P2.0 config, the P2.1 buffer and `net_http` transport, P2.2 extraction, the P2.3
Open-Meteo decision, the P2.4 weather page and the P2.7 offline snapshot are implemented with
host tests. P2.5 and P2.6 (endpoint health, mDNS) have not started, and neither the weather
path nor the new provisioning fields have been measured on hardware.

## 5. P3: stock quotes

| ID | Task | State | Acceptance |
| --- | --- | --- | --- |
| P3.1 | Watchlist record: eight symbols with display names | **implemented, host-tested** | Host test for ordering and label handling; names use ASCII labels from `app_config`, so GBK payload names never enter the display buffer; the two fallback entries are labelled `SSE IDX` / `GLD ETF` to match what is actually requested |
| P3.2 | Quote provider decision, recorded with evidence | **implemented, host-tested (settled 2026-11-17)** | Tencent quotes (`https://qt.gtimg.cn/q=`), keyless, HTTPS 200; GBK `~`-delimited text about 3 KB for eight symbols; field indices `[3]`/`[31]`/`[32]`/`[37]`; `930713` falls back to `sh000001`, `XAU` falls back to `usGLD`. Evidence in `project-plan.md` section 4.3 |
| P3.3 | Quote parser and data model | **implemented, host-tested** | Host tests against captured payloads, including malformed input; maps the delimited body into a bounded static record, no JSON |
| P3.4 | Polling scheduler: interval polling while the page is visible, failure backoff; session gating deferred to P4 | **in progress, pending integration** | 60-second interval (shorter than the weather page's 10 minutes), visible-only fetching; backoff and visibility covered by host tests (`net_schedule` already does) |
| P3.5 | Quote page: eight rows, label, price, change percent, change amount, turnover | **in progress, pending integration** | Own UI; sign formatting covered by host test; rendering marked Unverified until seen on the device |

## 6. P4: polish

| ID | Task | Acceptance |
| --- | --- | --- |
| P4.1 | CJK subset font generation pipeline, reproducible | Generation command recorded; glyph coverage checklist in the delivery report; on-screen rendering verified on device |
| P4.2 | Sleep policy: screen off, modem sleep, wake sources | Measured current draw recorded as a device result |
| P4.3 | Battery readout from the CW2017 gauge (**implemented**: the status and weather pages already show SOC, see `main/page_status.c:65`) | Reading compared against a reference measurement; accuracy limits stated |
| P4.4 | Memory accounting pass across all features | Free heap and largest free block recorded per feature combination |

## 7. P5: AMD Radeon Cloud usage

| ID | Task | Acceptance |
| --- | --- | --- |
| P5.1 | Header-aware GET: `net_http_get_ex()` with a header list and an optional status-code out-parameter, `net_http_get()` reduced to a wrapper, and the HTTP stub recording the headers it was given | Host tests assert the Authorization header is set exactly once on the usage path and not at all on the weather path, and that both call shapes still reach every existing exit branch |
| P5.2 | Compile-time key: `APP_CONFIG_AMD_KEY` in `main/app_config.local.h`, an accessor returning NULL when the section is absent, a boot self-check entry, plus the template and an `rc-` secret pattern in `tools/check_repo.py` | Contract tests cover a present, absent, empty and non-printable key; the template carries no real key; a deliberately planted `rc-` string fails the repository check |
| P5.3 | `usage_source`: URL build that never contains the key, parse into `usage_state_t` at 1e-4 points, formatters for points, token counts and the reset clock | Host tests run the documented payload plus a missing field, `null`, a string where a number belongs, out-of-range values, a document with `by_model` present and a truncated body; the URL test asserts the key string does not appear |
| P5.4 | `usage_view`: display state machine and the status-to-message table | Host tests cover no key, key rejected, rate limited, service unavailable, waiting for time, updating, retrying, and data with a stale status; the formatting table covers 8.1588, 0.0032, 0 and a six-figure cap |
| P5.5 | Multi-source worker: per-source schedule, visibility and refresh flags, at most one fetch per loop iteration | Host tests assert one source's failure does not clear the other's backoff, a hidden page never fetches, and the second source waits for the next iteration rather than sharing one |
| P5.6 | Usage page and ring wiring: `PAGE_USAGE`, `ROUTE_REFRESH_USAGE`, `page_switch()` in `main.c`, and its own layout | Ring and router host tests cover the three-page order and the per-page key table; the screen result is Unverified until seen on the device |
| P5.7 | Device measurement and delivery record | Body length, TLS chain result, heap watermark and the numbers against the console's Credits & Usage page are recorded; anything not measured is listed under Unverified |

P5.1 and P5.5 change shared code, so they land first and alone: a regression in the weather path
would otherwise be indistinguishable from a usage bug. Everything after them is additive.

**Decision: the usage record is not persisted.** An earlier draft of this plan gave usage its own
versioned NVS snapshot, mirroring the weather path. That was dropped on 2026-11-14 for three
reasons. First, the numbers this page exists to report reset at 00:00 Beijing time, so a snapshot
carried across the night is not stale but wrong, and a wrong quota is worse than a blank card
because the user believes it. Second, the day-boundary save policy that would have contained that
wrongness needs date arithmetic over the `+08:00` offset purely to decide when to hide a value
that should not have been stored at all. Third, it is the majority of the complexity in this
phase: a versioned layout, a generic blob store API and their tests, for a page a developer
opens while awake. The weather snapshot stays exactly as it is; it fills the seconds between wake
and the first successful fetch, and a temperature from last night is still roughly right, which
the usage quota is not. Usage therefore lives on the `app_data` bus for the session only, and a
reboot shows `Updating...` until the first request returns.

## 8. P6: Volcengine Agent Plan and account balance

| ID | Task | Acceptance |
| --- | --- | --- |
| P6.1 | `volc_sign`: V4 canonical request, string-to-sign and the chained HMAC-SHA256 over date, region, service and `request`, plus the signed-header list for both calls. Pure C with no ESP-IDF or mbedTLS calls in the logic layer, so the host tests it | Known-answer tests: SHA-256 of the empty string and of `{}`, the RFC 4231 HMAC vectors, and the canonical request and signature of the two documented calls against an independent expected value recorded in the test data. No formatted output ever contains a credential |
| P6.2 | Credential accessors `app_config_volc_ak()` and `app_config_volc_sk()`, the `main/app_config.local.h.example` template entries, the boot self-check, and an `AKLT` pattern in `tools/check_repo.py` | Contract tests cover both present, both absent, only one present (an invalid build), empty, non-printable and over-length values; a planted `AKLT...` string fails the repository check; the boot log states configured or not configured, never a value |
| P6.3 | Transport: `net_http_request_t` gains a method and a request body, `net_http_get_ex()` keeps GET with an empty body as its default, and the HTTP stub records the method and the body bytes | Host tests assert one POST for the plan call with the exact `{}` body, one GET for the balance call, unchanged behaviour on the weather, usage and quote paths, and a readable body on a non-2xx response |
| P6.4 | `volc_source`: URL, headers and body for both calls, parsers into `plan_state_t` and `balance_state_t`, the `ResponseMetadata.Error.Code` mapping, and the formatters for AFP at 1e-2, money in cents and the reset clock | Host tests run the documented payloads plus a missing field, `null`, a string where a number belongs, out-of-range values, one error envelope per mapped code, a truncated body and a non-object body; the URL test asserts no credential appears; the reset-clock test covers `HH:MM`, a missing value and an out-of-range epoch |
| P6.5 | Multi-source worker: `NET_SOURCE_PLAN` and `NET_SOURCE_BALANCE` with per-source schedule, visibility, refresh and backoff; no socket when the credential is missing; at most one fetch per loop iteration | Host tests assert isolated backoff, a hidden page never fetches, a missing credential publishes the not-configured status and opens zero sockets, a failure keeps the previous numbers and only moves the status, and two due sources fetch in separate iterations |
| P6.6 | Page and ring wiring: `PAGE_VOLC`, `ROUTE_REFRESH_VOLC` refreshing both sources, the five-page ring order, the page layout, and the pure view state table | Ring and router host tests cover the ring order, the per-page key table and an OK click refreshing both sources; view tests cover every failure mapping, the `CNY` and arrears lines and the hidden plan block; the screen result is Unverified until the device test |
| P6.7 | Device measurement and delivery record | Both TLS chains, signature acceptance, body sizes, the heap watermark, the numbers against the Volcengine console and the five-hour reset clock are recorded; anything not measured is listed under Unverified |

P6.3 changes shared code, so it lands first and alone, exactly like P5.1. P6.1 and P6.2 do not
depend on the transport and can land in any order. Nothing in this phase is persisted: plan
windows and balances are session-scoped for the reason recorded in `project-plan.md` section 4.6.

Status 2026-12-03: P6.1 through P6.6 are implemented and covered by host tests, and the
ESP-IDF build produces a verified merged image. A host-side authenticated read-only call with
the sub-user credential confirmed the signature construction and both endpoints, and its real
payloads pass the parsers; measured wire types are recorded in `project-plan.md` section 4.6.
P6.7 was measured on the reference device on 2026-12-03 with a REPL-enabled diagnostic build:
both endpoints and TLS chains passed, the signed headers were accepted, the on-device formatted
values match the host parser, a 1024-byte request-header buffer removed the IDF header-buffer
error, and the heap watermark was recorded. Human checks remain: panel rendering, the numbers
against the Volcengine console, and the failure-state screens.

## 9. Open decisions blocking work

These must be settled before the tasks that depend on them, and each is recorded as a decision
note rather than left implicit:

1. ~~Weather provider~~ - settled: **Open-Meteo**, keyless, location from the active profile
   (2026-11-01, see `project-plan.md` section 4.2).
2. ~~Stock provider: keyless endpoint or keyed API (blocks P3.2)~~ - settled: **Tencent
   quotes**, `https://qt.gtimg.cn/q=<code1>,<code2>,...`, keyless and unauthenticated
   (2026-11-17, see `project-plan.md` section 4.3). GBK `~`-delimited text, about 3 KB for
   eight symbols; names stay out of the display buffer, which uses ASCII labels from
   `app_config`. Unblocks P3.2.
3. ~~Provisioning transport for P1.6~~ - settled: **SoftAP**, no Bluetooth, no mini-program
   (2026-10-29, see `project-plan.md` section 4.1). ~~How provisioning is entered~~ is settled
   too: hold UP on the status page; leave with a long press on OK or after five idle minutes
   (`project-plan.md` section 9, item 5).
4. Audio: excluded this cycle; revisiting it invalidates the current memory budget.
5. Endpoint probe list contents for P2.5.
6. AMD key handling is settled: compile-time in `app_config.local.h`, no device editing
   (`project-plan.md` section 4.5). Whether `GET /v1/usage` counts against the per-minute
   allowance is open and does not block P5, because the 10-minute cadence is far below both
   documented limits.
7. ~~P6 scope~~ - settled 2026-12-03: the Agent Plan quota snapshot and the account available
   balance only (see `project-plan.md` section 4.6). Per-model detail, plan expiry, team seats,
   purchasing and Coding Plan are excluded, so P6.4 parses the two documents it is given and
   nothing else.
8. ~~P6 credential~~ - settled 2026-12-03: a read-only IAM sub-user AK/SK pair, compile-time in
   `app_config.local.h`, both macros present or both absent. Rebuilding and reflashing is the
   rotation path; NVS storage and a provisioning field stay a later option.
9. P6 console prerequisites: which IAM action identifiers a sub-user needs for `GetAFPUsage` and
   `QueryBalanceAcct` is not stated in the public documentation, and team Agent Plan needs a
   `SeatID` that no published API returns. Both are settled in the console before P6.7, and
   neither blocks P6.1 to P6.6, which report a 403 or a 404 as their own state.
10. The rate limits for the two P6 read actions are not published. The 10-minute cadence is
    orders of magnitude below every documented OpenAPI limit, so this changes documentation,
    not behaviour, like item 6.
11. `Currency` is absent from the published balance response table. P6.4 treats it as optional
    and the page labels domestic amounts `CNY` unless the field carries another value.

## 10. Suggested order

P0 firmware build (done), then P1.1 to P1.5 as one vertical slice (store, state machine,
worker). Next P1.8 preset seeding, because it is what first gives the pipeline real data, then
P1.7 status page, the first time the result is visible on the screen. After that P1.9 and P1.10
for provisioning, then P2.1 and P2.2 (shared client and parser), P2.3 and P2.4, then P5, then
P6, then P3, and P4 last.

P5 comes before P3 because both need the multi-source split and P5 is the smaller slice: one
endpoint, one resource shape, no trading calendar. Proving the split there keeps a stock-quote
bug from hiding behind a refactor.

P6 follows P5 for the same reason and adds the only new transport capability in this plan, a
signed request with a method and a body. It goes before P3 because it needs no trading calendar,
no font and no new asset; if the signature module needs a second iteration, it should not hold
the stock page behind it.

## 11. Portability tasks (conditional)

The chosen workflow is: edit on Windows, verify on CI, flash on Windows. Under that workflow the
gate never runs on Windows, so PT.1 to PT.3 below are **not needed**. They are recorded so the work
is scoped if the decision ever changes.

| ID | Task | Status | Acceptance |
| --- | --- | --- | --- |
| PT.1 | Detect a missing host compiler in `validate.sh` and fail with a clear message | not needed | Simulated on Linux with `CC=/nonexistent`; message names the compiler requirement |
| PT.2 | Accept a preinstalled `actionlint` without calling the installer | not needed | Documented path plus a check that prints the fix |
| PT.3 | Replace `install -m 0644` with a portable copy | not needed | Gate passes without GNU `install` |
| PT.4 | Pin line endings with `.gitattributes` | **done** | Fresh Windows checkout yields LF; scripts run without `/usr/bin/env` errors |

PT.4 is done because it is the only hard prerequisite of the Windows-editing workflow: without it a
single checkout on Windows can write CRLF into the working tree and break every shell script.

The reason PT.1 to PT.3 are deferred rather than dropped: they only matter if a Windows-native gate
becomes a requirement, and each is small enough to pick up later without redesign.
