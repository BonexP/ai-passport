<p align="right">
  <a href="project-plan.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# Project Plan: All-in-One Firmware for FoloToy AI Passport

Scope: custom firmware built on the `FoloToy/ai-passport` baseline (ESP-IDF 5.5.3).
Status: P1 complete. Storage, boot sweep, status page, preset seeding and SoftAP provisioning are implemented and pass the host tests and the firmware build. The device test on 2026-10-31 covered flashing, provisioning, joining the submitted network and every long-press menu page; three provisioning items remain unmeasured, see `task-breakdown.md`. P2 is in progress: the compile-time config, per-profile coordinates and place name, SNTP, the HTTPS transport, the weather page and the offline snapshot are implemented with host tests; the weather page and the new provisioning fields have not been measured on hardware. P5 (the AMD Radeon Cloud usage
page, section 4.5) is in progress: the transport, the compile-time key, the usage parser and the
display logic are implemented with host tests; the multi-source worker and the page are now
implemented too, leaving only the device measurement. The
usage record stays in RAM for the session only: it is not snapshotted to NVS, because the quota
resets at midnight Beijing time and an overnight copy would be wrong rather than merely stale.
It is ordered before P3. P6 (the Volcengine Agent Plan and account balance page, section 4.6)
is implemented: both API contracts were researched on 2026-12-03 against the official
documentation, P6.1 through P6.6 are merged into `feature/my-custom` with host tests and a
passing firmware build, and only the device measurement (P6.7) remains.
Research date: 2026-10-27, against upstream `main` at `006c227`. AMD Radeon Cloud API research: 2026-11-10, against documentation last updated 2026-11-03. Volcengine control-plane and billing API research: 2026-12-03, against documentation read the same day.

Bottom line: the feature set is feasible without an external helper service. The only
hard constraint is RAM: the board has no PSRAM, so features compete for roughly 320 KB
of internal SRAM instead of disk or network budget. That constraint decides ordering and
concurrency, not feasibility.

## 1. Objective

One firmware that covers:

1. Multi-location Wi-Fi profiles with automatic roaming between them (home, office, other).
2. Stock quotes for a fixed watchlist.
3. Weather for the current location.
4. Local network endpoint health checks and mDNS service discovery.
5. AMD Radeon Cloud usage and daily quota for the developer's own API key.

The device is standalone. There is no LAN hub, no companion server, and no dependency on
another machine being powered on. Every feature must either work from the device alone or
degrade to a clearly displayed offline state.

## 2. Hardware envelope

Sources: `components/bsp/include/bsp_pins.h`, `docs/hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.md`,
`README.md` capability table.

| Item | Fact | Consequence |
| --- | --- | --- |
| MCU | ESP32-C3, 8 MB flash, no PSRAM | Everything lives in internal SRAM; Wi-Fi, TLS, LVGL and audio compete |
| Display | ST7789 240x320 portrait, RGB565, LVGL 9, 24 KB pool plus one 9.6 KB DMA buffer | One quote screen fits; no double buffering, no large images |
| Buttons | UP / DOWN / OK on a shared GPIO0 ADC ladder | Callbacks must not block; network work goes to worker tasks |
| Audio | ES8311 I2S full duplex, demo recording buffer about 96 KB | Audio and full networking cannot both stay resident |
| Radio | Wi-Fi 2.4 GHz STA and NimBLE share the chip, but not the RAM budget | Networking (STA) and provisioning (SoftAP) are separate modes and never run together, enforced by `wifi_radio_owner`; provisioning never enables Bluetooth |
| Battery | CW2017 fuel gauge | Continuous Wi-Fi polling needs a sleep policy |

Upstream's own rule (`AI_HARDWARE_DEVELOPMENT_GUIDE.md`) requires rechecking the 24 KB LVGL
pool, 9.6 KB LCD DMA, I2S DMA, the 96 KB recording buffer, radio stacks, task stacks, total
free heap and largest free block whenever network, TLS, audio or assets are added. The
baseline explicitly anticipates network features and supplies the accounting checklist.

## 3. Baseline behaviour

`main/demo_wifi.c` (the upstream scan-only demo, deleted in this repo) scans for access points only. It does not associate, does not store
credentials and does not perform any HTTP request. A search across `main/` and
`components/` finds no use of `esp_http_client`, `esp_tls` or a JSON parser.

Networking, storage of credentials, HTTP, TLS and JSON parsing are all our work. The good
news: `esp_http_client`, `esp-tls` (mbedTLS), `nvs_flash`, `esp_ping`, `mdns` and `json`
are all built-in ESP-IDF 5.5.3 components, so no new managed dependency is required.

## 4. Feature assessment

### 4.1 Multi-location Wi-Fi profiles: feasible, lowest risk

Mechanism, using only built-in APIs:

1. Store N profiles in NVS as `{name, ssid, password, location}` plus an `active_index`. Only *which*
   network succeeded is kept, never *when*: the board has no RTC, so a timestamp would not
   survive a reboot, and `active_index` is the only input the state machine needs.
2. On boot, try `active_index` first; on failure iterate the list with a per-profile timeout
   of about 10 seconds; if all fail, stay on the status page with the reason shown and wait for
   a long press on UP to enter provisioning.
3. On disconnect, re-run the whole scan instead of retrying only the last SSID, so the device
   follows the user from home to office.
4. Provisioning uses SoftAP, with **no Bluetooth and no companion mini-program**: the board
   raises an open hotspot (no password, one client, channel 1) and serves a minimal web form,
   the phone's browser submits SSID and password, and the device writes NVS and reboots without
   an APSTA pre-check; the boot sweep verifies the credentials. No captive portal: three buttons and a small screen are enough
   to show the hotspot name and address, while captive-portal probing differs enough across
   phones that verifying it costs far more than it returns.
5. Preset credentials seed the first connection only; see below.
6. Each profile carries a latitude/longitude pair and a place name (record v3; v2 stays
   readable). Weather follows whichever network is connected; a network without coordinates
   shows `Location not set`. The provisioning form keeps coordinates optional but requires the
   pair to be filled together.

The state machine is pure logic and must be extracted into host-testable code, per upstream
policy. This is the same pattern the `xiaonuo-jianlu` reference application uses.

**Preset credentials: they solve the first connection, not network switching.** The firmware
may carry personal networks, up to `WIFI_PROFILE_MAX` (8):

- On boot the profile store is loaded; **when and only when it is empty**, the presets are
  written into it (`add` then `save`). From then on they are ordinary records that take part in
  the normal sweep. `add` promotes the first entry to active on an empty store, so the first
  preset is tried first.
- A non-empty store means nothing happens. Deleting every network therefore means "factory
  reset", and the next boot re-seeds the presets. That is deliberate: it avoids an
  "already-seeded" flag, the exact kind of field that was removed on 2026-10-29.
- **A preset never merges with an existing record.** Seeding requires an empty store, so there
  is no existing record to collide with. The only possible collision is two lines of the same
  preset file naming one SSID; the first wins and the later one is skipped.
- A single invalid entry (empty SSID, more than 32 bytes, a password over 64, a display name
  over 23) skips just that entry rather than leaving the device with no networks at all.

Mechanism: preset values and the quote watchlist live together in
`main/app_config.local.h`, which must be listed in `.gitignore`, and that entry has to be
committed before the file is ever created - once a path has been in the index, it stays in the
scan forever. The tracked `main/app_config.h` only declares the accessor contract; the
`__has_include` fallback lives in `main/app_config.c`, so credentials compile into a single
translation unit and neither tests nor the service layer can see them. `wifi_presets` keeps only
the seeding behaviour. Kconfig was rejected because it has no arrays and because `$`, `"` and
`\` in a password need escaping.

Three hard boundaries:

- **Personal.** A preset may only be the developer's own network. Never commit the real
  credentials of an employer, a university, a client, or anyone else, and never commit a
  public network's account just because it is convenient for testing.
- **Never in version control.** The local header is ignored and does not exist on CI, so CI
  builds firmware with no presets at all and those characters never exist in the repository.
- **Not a security boundary.** The strings land in the firmware's `.rodata` as plaintext and
  can be extracted from the device. A preset buys "no provisioning step", not "hidden
  password"; protecting credentials requires NVS or Flash encryption, which this phase does
  not do. Neither documentation nor UI may imply that a preset protects a password.

### 4.2 Weather: feasible, simplest network feature

A single HTTPS GET returning a small JSON document (about 0.5 KB for current conditions),
parsed by the minimal field extractor into a bounded static buffer.

Decided: **Open-Meteo** (`api.open-meteo.com`, no key). The request uses
`current=temperature_2m,weather_code&timezone=auto`; `timezone=auto` makes the returned
observation time local, so no timezone table is needed. The location comes from the active
profile's coordinates. The keyless endpoint avoids building a second provisioning path for a
secret; a keyed free tier (QWeather and similar) would leave the key in NVS and still need
editing and revocation paths.

Cadence: fetch only while the weather page is visible, every 10 minutes after a success, with
exponential backoff from 30 seconds up to 5 minutes after a failure.

### 4.3 Stock quotes: feasible, data volume is the constraint

Watchlist: SSE Composite Index (labelled `SSE IDX`), AI ETF, Nasdaq 100, S&P 500, NVIDIA,
Tesla, SPDR Gold ETF (labelled `GLD ETF`), Micron. The two fallback entries are labelled after
the instrument actually requested, so the on-screen label always matches the payload.

Data source settled on 2026-11-17: **Tencent quotes** at
`https://qt.gtimg.cn/q=<code1>,<code2>,...`, one GET carrying a comma-separated code list.
Evidence, measured against the live endpoint:

- Keyless and unauthenticated; HTTPS returns 200. No secret, so no provisioning path and
  nothing to commit.
- The body is GBK-encoded `~`-delimited text, not JSON, of the form
  `v_sh000001="1~name~code~price~..."`. Roughly 0.4 KB per symbol, so eight symbols are
  about 3 KB and fit a static buffer with room to spare.
- Names in the payload are GBK Chinese and never enter the display buffer. The page uses
  the ASCII label from `app_config` (for example `NVDA` or `SSE IDX`), which avoids both
  encoding conversion and the missing-CJK-glyph problem of the default Montserrat font.
- Symbol mapping: six-digit A-share codes take an `sh` or `sz` prefix; US letter codes take
  a `us` prefix. Two watchlist entries have no usable payload in this format at Tencent, so
  they fall back, and their labels name the fallback instrument rather than the original
  target: `930713` (CSI AI Index) has no `~`-formatted data and falls back to `sh000001`
  (SSE Composite Index, labelled `SSE IDX`), while `XAU` (London gold is comma-delimited)
  falls back to `usGLD` (SPDR Gold ETF, labelled `GLD ETF`).
- Field indices are 0-based, taken from measurement: `[3]` current price, `[31]` change
  amount, `[32]` change percent, `[37]` turnover (in 10k CNY for A-shares and ETFs, in USD
  for US equities).

Display: a 240x320 portrait screen fits eight rows of
label / price / change percent / change amount / turnover.

Change indication (planned): colour and arrow follow the region of each instrument, so colour
alone also tells a domestic listing from an international one. Chinese listings (`sh`/`sz`
codes) keep the mainland convention — **red for a rise, green for a fall**; international
listings (`us` codes) use the international convention — **green for a rise, red for a fall**.
The rise/fall marker becomes a solid (filled) up/down triangle instead of the ASCII `^`/`v`
caret, so it reads clearly on the small screen. The region comes from the symbol prefix already
in the watchlist, so no new field is added; this is a display-only convention and does not touch
parsing or polling. The current build still uses one scheme for every row (red up / green down
with an ASCII caret) until this change is implemented.

Polling: every 60 seconds, shorter than the weather page's 10 minutes, and only while the
quote page is visible. Market-hours gating (A-shares and US equities) is pure logic and must
be host-tested, but it is deferred to P4, consistent with section 8; the current slice polls
on a fixed interval with visibility gating only.

### 4.4 Local network probe: feasible once narrowed

- ICMP reachability for a small known endpoint list via `esp_ping`. Cheap.
- mDNS browsing for advertised services via the built-in `mdns` component.
- A full /24 TCP port scan is rejected: one TCP probe costs roughly 100 to 300 ms on 2.4 GHz,
  a sweep takes minutes, and the screen cannot present the result usefully. It also competes
  with the audio and TLS memory budget for no product value here.

Defined scope: "are the endpoints I care about reachable, and what services are advertised
on this network". The endpoint list is user-editable in NVS.

### 4.5 AMD Radeon Cloud usage and quota: feasible, one authenticated GET

Objective: a product page showing today's Token Factory spend against the daily cap, what is
left of it, when it resets, and today's request, token and error counts for the developer's own
API key.

Every fact below was read on 2026-11-10 from the official documentation (last updated
2026-11-03); the pages are listed in section 10.

| Fact | Consequence for the design |
| --- | --- |
| `GET https://developer.amd.com.cn/radeon/api/v1/usage`, API-key auth, China site only | The gateway prefix `/radeon/api` is part of the address. `/v1/usage` without the prefix is the same endpoint, according to the documentation; the client uses the prefixed form, which is the one the documentation's own curl shows |
| `Authorization: Bearer rc-...` | `net_http_get()` sets a fixed User-Agent and nothing else today. A header list and a status-code out-parameter have to be added before this endpoint can be reached at all; this is the only interface change the feature forces on existing code |
| `daily_cost_limit_usd`, `daily_cost_used_usd`, `daily_cost_remaining_usd`, `daily_reset_at`, `daily_reset_timezone`, `today.{requests,errors,total_tokens,prompt_tokens,completion_tokens,cost,last_request_at}`, `last_30_days.{requests,total_tokens,cost}`, `all_time.*`, `by_model[]`, `recent[]` | Everything the page shows sits at depth 0 or 1, inside `json_field`'s existing limits (4 segments, 64-byte path). `by_model` and `recent` are arrays, and the extractor treats an array as an opaque value, so neither is reachable without a second parser. v1 shows neither |
| The `_usd` suffixes are Token Factory points, not currency. The documentation states this twice, and the values are unrelated to account credits | The page labels the unit `pts` and never prints `$`. A dollar sign would misstate the balance, which is the one thing this page exists to report |
| `daily_cost_limit_usd` is per account and changes over time; `rpm_limit` is per key | Never compile a cap in. Render the cap from the last response, and treat a missing cap as unknown rather than zero |
| The daily period is the calendar day in Beijing time; `daily_reset_at` carries the exact instant with a `+08:00` offset | Show the clock time taken from `daily_reset_at`. A countdown would need ISO-8601-with-offset to epoch arithmetic and buys nothing when the reset is always 00:00 |
| `401` covers both a missing header and a rejected key, `429` carries `Retry-After`, `502` and `503` are transient, and errors arrive in two different envelopes (`error` or `detail`) | The page tells "key rejected" apart from "rate limited" and from "service unavailable". That distinction is the whole answer to "why is the card empty", and a single generic failure code cannot carry it |
| `include_recent` defaults to `false` | Omit the parameter. `recent` is the only unbounded part of the document, and the screen has no room for request-level detail |
| Response size: the documented example measures about 0.6 KB compact and 0.8 KB indented, `by_model` included | Fits the shared body buffer with a wide margin. The buffer was raised from 4 KB to 8 KB on 2026-11-19 after the live payload measured 4.3 KB (commit `46eb0c9`). Truncation is a parse failure with its own message; partial numbers are never displayed |

Decision: one authenticated GET per fetch, parsed by the existing field extractor into a second
record on the `app_data` bus, and rendered on a new page in the product ring: status, weather,
usage, status. The record lives in RAM for the session only; see the note on persistence below.

Non-goals for v1, so the slice stays reviewable:

- No per-model breakdown. `by_model` is an array, the extractor does not descend into arrays,
  and eight models would not fit the panel either.
- No `recent` request list and no `all_time` totals.
- No countdown, no chart, no alert when the quota runs low. The page reports numbers; nothing
  acts on them.
- No key editing on the device. The key is compile-time, exactly like the Wi-Fi presets in
  section 4.1; rotating it means rebuilding and reflashing.

Cadence: the 10-minute interval the weather page already uses, unchanged. Quota is metered
server-side and only moves when the account makes model calls, which this device does not do;
the page is a monitor, not a meter. Six requests per hour is far below both documented limits
(30 rpm per key, 20 rpm per account).

**Key handling.** The key is a secret and follows the preset rules without exception:

- `APP_CONFIG_AMD_KEY` lives in `main/app_config.local.h`, which git ignores. The tracked
  `app_config.h` declares only an accessor returning `const char *` (NULL when the section is
  absent), and `app_config.c` stays the only translation unit that includes the local header.
- The key lands in `.rodata` in plaintext and can be extracted from a flash dump. This is not a
  security boundary: it keeps a key out of git, not off the device. Neither the code nor the UI
  may imply otherwise.
- A CI build carries no key. The page then renders "Key not configured" and opens no socket.
- The key never appears in a URL, so request URLs stay safe to log; it appears in exactly one
  header. No log line may print that header, and `net_http` keeps its existing "no logging"
  property.
- `tools/check_repo.py` gains an `rc-` key-shape pattern in `SECRET_PATTERNS`, so a key committed
  anywhere in the tree fails the static gate. The pattern requires 20 or more ASCII alphanumerics
  after the prefix, so the documentation's masked example and the template's placeholder do not
  match it.

**What the network layer has to change.** The weather slice is single-source by construction:
one schedule, one visibility flag, one refresh flag, one snapshot, one state record. A second
source needs three splits, all host-testable:

1. `net_http_get_ex()` takes a header list and an optional status-code out-parameter;
   `net_http_get()` becomes a wrapper that passes neither, so the weather path and its existing
   tests stay untouched. The HTTP stub must record headers for this to be testable at all; today
   it discards them.
2. `net_schedule` itself needs no change, because the struct is already self-contained and a
   second instance is enough. The worker changes instead: per-source visibility, per-source
   refresh, and at most one fetch per loop iteration, so the 4-second stop budget still covers a
   single in-flight TLS session.
3. `app_data` gains `usage_state_t` beside `weather_state_t`. One bus, one critical section, one
   `seq` per record; the UI redraws when either sequence moves.

`main.c` needs the same treatment: its ring transition is a two-page special case today
(status to weather, weather to status) and must become one `page_switch(page_id_t)` before a
third page turns six transitions into six branches.

**Persistence: weather keeps its snapshot, usage does not.** These two are not symmetric and the
asymmetry is deliberate. The weather snapshot exists to fill the seconds between wake and the
first successful fetch, and last night's temperature is still roughly right; the page marks it
`Offline - saved` and prints the moment it was taken. The usage quota resets at 00:00 Beijing
time, so a record carried across the night is not old but wrong, and a wrong balance is worse
than an empty card because the user acts on it. Day-boundary arithmetic over the `+08:00` offset
would be needed only to hide a value that should never have been written. Usage is therefore
session-scoped on the `app_data` bus: a reboot shows `Updating...` until the first request
returns. This also keeps `net_snapshot_store` single-purpose, with no generic blob layer.

**Display.** 240x320 portrait, the existing product shell, no new visual language:

| Row | Content | Source field |
| --- | --- | --- |
| Header | `AI PASSPORT`, battery | existing `ui_product_header` |
| Title | `AMD Cloud` | static |
| Main card | remaining points at 2 decimals; below 1 point keep 4 decimals, so `0.0032` does not read as `0.00` | `daily_cost_remaining_usd` |
| Card detail | `1.84 / 10.00 used` plus a 2 px used-over-limit bar | `daily_cost_used_usd`, `daily_cost_limit_usd` |
| Line | `Reset 00:00` | `daily_reset_at` |
| Line | `Today 142 req  88.2k tok  3 err` | `today.*` |
| Line | `30d 39.77 pts` | `last_30_days.cost` |
| Footer | `OK refresh   UP/DOWN page` | existing convention |

Points are stored as fixed-point integers at 1e-4 points, matching the four decimals the API
returns, so no floating-point value survives the parser; the range, about 214,000 points, covers
every plausible cap. Token counts are abbreviated with integer arithmetic (`88214` becomes
`88.2k`), because the device never formats a float. `usage_format_points()` and the used-over-limit
percentage are pure functions with host tests.

**Failure display.** The last good numbers stay on screen with their timestamp, exactly as the
weather page behaves. A failure republishes only the status field, so a rejected key does not
erase the quota it was showing. The status line distinguishes: no key configured, key rejected
(401, 403), rate limited (429), service unavailable (5xx or transport), truncated response.
`usage_view_state()` and its table are host-tested; only the glyphs on the panel stay unverified
until the device test.

**Memory cost.** No new task, stack or buffer: the same worker, the 8 KB body it shares with
every other source, one TLS session at a time, fetches strictly sequential. The additions are
one `usage_state_t` (about 72 bytes) on the bus and the page's LVGL objects. The heap watermark
is recorded with the P5 device test like every other feature.

### 4.6 Volcengine Agent Plan quota and account balance: feasible, two signed requests

Objective: one product page showing the Agent Plan quota snapshot of the developer's own
subscription and the current available balance of the Volcengine account. Both facts live in
the Volcengine control plane, not in the data plane the device already talks to.

The first paragraph below was read on 2026-12-03 from the official API documentation and the
published ARK API catalog (section 10 lists the pages). One authenticated read-only call per
endpoint was then made on 2026-12-03 during device-test preparation, and the measured differences
from the published field tables are recorded inline: `Quota`/`Used` arrive as JSON numbers (up to
four decimals) although the field table calls them strings, `PlanType` arrives lowercase, and
`Currency` is present with value `CNY`. No credential or account figure is recorded here.

| Fact | Consequence for the design |
| --- | --- |
| Plan quota: `POST https://ark.cn-beijing.volcengineapi.com/?Action=GetAFPUsage&Version=2024-01-01` with the empty JSON body `{}` | One request with no parameters: the subscription is identified by the credential, so the device cannot ask for the wrong account's plan |
| Balance: `GET https://billing.volcengineapi.com/?Action=QueryBalanceAcct&Version=2022-01-01`, no parameters | A second request against a different host and service. Both fit the existing transport once it can send a method and a request body |
| Both APIs authenticate with the Volcengine V4 HMAC-SHA256 signature over an AK/SK pair. ARK API keys are data-plane credentials; their `Authorization: Bearer` form is not accepted by the control plane | One credential set covers both sources. The AMD `rc-` key path stays untouched, and an ARK model key is never reused for account data |
| Plan response: `Result.PlanType` (`Small`/`Medium`/`Large`/`Max`; measured lowercase) and the windows `AFPFiveHour`, `AFPDaily`, `AFPWeekly`, `AFPMonthly`, each holding `Quota` and `Used` (published as decimal strings; measured as JSON numbers with up to four decimals) plus `SubscribeTime` and `ResetTime` (epoch milliseconds) | Fields sit at `Result.<window>.<field>`, inside the existing extractor's depth and path limits; there is no array to descend, so `json_field` is enough. The parser accepts both representations and rounds to 1e-2 AFP, so a documentation-versus-wire mismatch cannot blank the page |
| Balance response: `Result` with `AccountID`, `AvailableBalance`, `CashBalance`, `CreditLimit`, `FreezeAmount` and `ArrearsBalance`, all amounts as two-decimal strings; `AvailableBalance = CashBalance + CreditLimit - FreezeAmount - ArrearsBalance`, and a negative available balance means arrears | Amounts are parsed into fixed-point cents, never floats. The page can state the available balance and the arrears amount separately instead of collapsing them |
| `Currency` appears in the API metadata contract but not in the published response table; measured to be present as `"CNY"` | Treat it as optional and let a present value override the `CNY` default. A currency symbol invented when the field is missing would misstate money |
| Signature: canonical request over the method, URI, canonical query string, signed headers (`host`, `x-date`, and `x-content-sha256` when a body is sent) and `HexEncode(SHA256(body))`; then HMAC-SHA256 chained over date, region, service and `request`; final header `Authorization: HMAC-SHA256 Credential=<AK>/<YYYYMMDD>/cn-beijing/<service>/request, SignedHeaders=..., Signature=...` | The firmware implements the algorithm itself: about five HMAC-SHA256 calls and two SHA-256 calls per request, all available in mbedTLS and cheap at 160 MHz |
| `X-Date` is the current UTC second and the default signature validity is 900 seconds | SNTP is already a hard gate for TLS. A clock outside that window fails as `InvalidTimestamp`, which must stay distinct from a rejected credential |
| Errors arrive as HTTP 4xx/5xx **with** a JSON body: `ResponseMetadata.Error.Code` takes values such as `InvalidAccessKey`, `SignatureDoesNotMatch`, `InvalidTimestamp`, `ResourceNotFound.Plan` (no personal Agent Plan), `OperationDenied.CheckAllowActionKey`, `FlowLimitExceeded`, `ServiceUnavailableTemp`, `InternalError` | Unlike the AMD path, the body must be inspected on non-2xx before the page claims "bad response": "not subscribed" and "key rejected" are different answers to "why is this card empty" |
| Response sizes: `GetAFPUsage` about 585 bytes and `QueryBalanceAcct` about 330 bytes | Both fit the shared 8 KB body buffer. Two fetches per cycle stay sequential, so one TLS session is in flight at a time |
| Subscription state: `POST /?Action=GetPersonalPlan&Version=2024-01-01` with `{"Plan":"AgentPlan"}` returns the plan `Status` and `EndTime` | Out of scope for v1: `PlanType` in the usage response is enough to name the plan, and subscription expiry is not what this page is for |

Decision: a new ring page (`PAGE_VOLC`) fed by two new worker sources, one per control-plane
call, rendered by a pure view module and host-tested like the usage page. The two sources share
the signature module and the error-envelope parser.

Implementation status (2026-12-03): `volc_sign` implements SHA-256 and HMAC-SHA256 in pure C
and builds the V4 canonical request and signature; its host tests reproduce the official GET
sample's canonical hash and reproduce the independent expected signatures for both calls.
`volc_source` owns the two signed calls, the strict fixed-point parsers (AFP at 1e-2, money in
cents) and the `ResponseMetadata.Error.Code` mapping. `net_worker` fetches at most one of the
two new sources per loop iteration with independent schedules and backoff, and a missing
credential opens no socket. `page_volc` and `volc_view` render the two cards over the five-page
ring. The repository static gate and the ESP-IDF firmware build both pass.

Device measurement (P6.7, 2026-12-03, reference device with a REPL-enabled diagnostic build):
both endpoints authenticate and return 200, both TLS certificate chains validate, the
`Authorization` headers are accepted, and the values formatted on the device match the host
parser on the same payloads (`Agent Plan - Small`, the three window lines, the reset clock and
the `CNY` balance line). The signed header set does not fit the default 512-byte request-header
buffer: esp_http_client splits the write and the request still succeeds, but logs
`HTTP_HEADER: Buffer length is small to fit all the headers` on every signed call, so
`net_http` now uses a 1024-byte request buffer. After both fetches settle, the diagnostic build
reports 57,960 bytes free, a 43,008-byte largest internal block and a 10,320-byte minimum
watermark (REPL overhead included). Still human-verified: the panel rendering, the numbers
against the Volcengine console and the failure-state screens; per-account `Currency` remains an
observation, not a guarantee.

**Credentials and least privilege.** The AK/SK pair is far more powerful than the AMD usage key,
so the credential is a read-only IAM sub-user, never the root account, and the topology stays
device-only per section 5:

- `APP_CONFIG_VOLC_AK` and `APP_CONFIG_VOLC_SK` live in `main/app_config.local.h`, which git
  ignores, exactly like `APP_CONFIG_AMD_KEY`. `main/app_config.h` declares two accessors
  returning `const char *` (NULL when the section is absent), and `main/app_config.c` remains
  the only translation unit that includes the local header.
- The boot self-check accepts "both present and well-formed" or "both absent"; one without the
  other is an invalid build, because a half key cannot sign anything and would only produce a
  misleading failure.
- A CI build carries no credential. The page then renders `Not configured` and opens no socket,
  the same build-form rule item 12 records for the AMD page.
- The pair lands in `.rodata` in plaintext and can be extracted from a flash dump. This is not a
  security boundary: it keeps the secret out of git, not off the device. Least privilege and
  rotation are what bound the damage, and neither the code nor the UI may imply that the
  firmware protects the credential.
- The AK has the `AKLT` prefix, so `tools/check_repo.py` gains a `AKLT` secret pattern. The SK
  has no stable shape and cannot be pattern-matched; the tracked template stays a placeholder.
- The secret appears only in the `Authorization` header. No log line prints a header, a
  canonical request or a signature, and `net_http` keeps its existing no-logging property.
- Rotating the credential is a rebuild and reflash, the same answer as item 11.

**What the network layer has to change.** The control plane is the first caller in this project
that needs a method and a body, and its errors carry meaning in the response body:

1. `net_http_request_t` gains a method and a request body. `net_http_get_ex()` keeps GET with an
   empty body as the default so the weather, usage and quote paths and their tests stay as they
   are; the plan call sends `{}` as a POST and the balance call stays a GET.
2. `net_worker` gains `NET_SOURCE_PLAN` and `NET_SOURCE_BALANCE`. Each has its own schedule,
   visibility and refresh flag like every P5 source, and both report at most one fetch per loop
   iteration.
3. A source whose credential is missing never opens a socket and publishes its own
   "not configured" status, so a CI build shows a build form rather than a network failure.
4. Non-2xx bodies are parsed for `ResponseMetadata.Error.Code` before the transport result is
   reported, because the outcomes behind a 4xx are not interchangeable.

**Persistence: none.** Plan windows reset on the server side and the balance moves whenever any
service on the account is used, so a record read at 23:59 is not "old" the next morning but
wrong, which is the same reasoning item 13 records for the AMD quota. Both records live on the
`app_data` bus for the session only; a reboot shows the status card until the first response.

**Display.** 240x320 portrait, the existing product shell, no new visual language:

| Row | Content | Source field |
| --- | --- | --- |
| Header | `AI PASSPORT`, battery | existing `ui_product_header` |
| Title | `Volcengine` | static |
| Plan card | `Agent Plan - Large` | `Result.PlanType` |
| Plan line 1 | `5h 12.5 / 50.0 AFP`, a 2 px used-over-limit bar and `reset 18:00` | `AFPFiveHour.Used`, `.Quota`, `.ResetTime` |
| Plan line 2 | `Week 150.0 / 500.0` | `AFPWeekly.*` |
| Plan line 3 | `Month 850.5 / 2000.0` | `AFPMonthly.*` |
| Balance card | `Balance 77.01` with the unit `CNY` | `Result.AvailableBalance` |
| Balance detail | `Cash 83.01  Arrears 0.00` | `Result.CashBalance`, `Result.ArrearsBalance` |
| Footer | `OK refresh   UP/DOWN page` | existing convention |

Quota values are stored as fixed-point integers at 1e-2 AFP, so no float survives the parser;
money is stored as cents for the same reason. The reset clock is `ResetTime` epoch milliseconds
plus the fixed +08:00 offset of the `cn-beijing` control plane, formatted as `HH:MM` by a pure,
host-tested function; weekly and monthly reset dates are not shown because a calendar date adds
formatting cost for no decision the page supports. The `AFPDaily` window is parsed but not
rendered: it applies only to some model classes and would read as a false zero on accounts
where the server returns `0`.

**Failure display.** The two sources fail independently and neither erases the other's numbers:

| Situation | Response mapping | Page text |
| --- | --- | --- |
| No credential in the build | no request, no socket | `Not configured` |
| `InvalidAccessKey`, `SignatureDoesNotMatch`, HTTP 401 | credential rejected | `Key rejected` |
| `InvalidTimestamp`, HTTP 400 | clock outside the signature window | `Check clock` |
| `ResourceNotFound.Plan`, HTTP 404 | account holds no personal Agent Plan | `No Agent Plan` |
| `OperationDenied.CheckAllowActionKey`, HTTP 403 | action not allowed for this credential | `Not allowed` |
| `FlowLimitExceeded`, HTTP 429 | rate limited | `Rate limited` |
| `ServiceUnavailableTemp`, HTTP 5xx, timeout, TLS or transport failure | transient | `Unavailable` |
| Oversized or unparsable body | truncation or bad document | `Bad response` |

A successful response keeps the last good numbers on screen and updates only its status line,
exactly like the usage page. The mapping table is a pure function with host tests; only the
glyphs on the panel remain unverified until the device test.

**Cadence.** The 10-minute interval and the 30-second-to-5-minute backoff already used by the
other sources, unchanged, and fetches happen only while the page is visible. OK click asks the
worker to refresh both sources. Plan quota and balance move only when the account is used
elsewhere, so ten minutes is a monitor's cadence rather than a meter's; the rate limits for
these two read actions are not published (section 9, item 17).

**Memory cost.** No new task, stack or buffer. The signature path adds a few hundred bytes of
worker stack for the canonical request and the chained HMAC context; the two records add about
200 bytes on the `app_data` bus and the page adds its LVGL objects. The TLS peak and the 4-second
stop budget are unchanged, because the two calls share the one worker and the one body buffer.

**Non-goals for v1**, so the slice stays reviewable:

- No purchase, renewal, seat assignment or credential rotation on the device. The page reads,
  and nothing acts.
- No team Agent Plan: `GetSeatAFPUsage` needs a `SeatID` the device cannot discover from a
  published API (section 9, item 16).
- No Coding Plan: its personal usage wire contract is not published and the CLI projection is
  not evidence of one. The slice handles a 404 as `No Agent Plan` rather than guessing.
- No per-model usage detail, no bill or invoice history, no alert thresholds.
- No device-side credential editing in this slice. NVS plus a provisioning field remains a
  later option with the same treatment as a Wi-Fi password.

## 5. Architecture: device-only

```
[AI Passport]
  Wi-Fi profile manager (NVS + state machine)
        |
  worker task: HTTP/TLS client, bounded static buffers, JSON parse
        |
  data model (weather, usage, quotes, endpoint status) in RAM, last snapshot in NVS
        |
  LVGL UI task (bsp_lvgl_lock held for every access)
```

Design rules that follow from having no hub:

- Credentials, if any, live in a NVS record or in a git-ignored local header, never in a
  committed file and never in an image published as a release.
- Each network feature owns a small bounded buffer allocated at boot when the heap is healthy.
- No feature may block the LVGL task or a button callback.
- Offline behaviour is explicit: show the last snapshot from NVS with a visible stale marker
  and the timestamp of the snapshot. A snapshot carries no network identity, so it is shown
  only when there is no connection or the current profile has a location; a connected network
  without a location is the terminal `Location not set` state, never another network's data.
- mDNS discovery must fall back to cached direct addresses when a router does not forward
  multicast (RFC 6762 section 8.1). This is a known failure mode recorded in the reference
  application.

## 6. Chinese text

Default Montserrat has no CJK glyphs; UTF-8 compiling successfully does not mean it renders.
Two routes:

- **A (recommended):** generate a GB2312-covering subset (about 7,000 glyphs at 16 px) from
  Noto Sans SC with `lv_font_conv` and commit the generated C file. 8 MB flash has room.
- **B:** collect only the characters the application uses. Smaller, but every new string
  requires regenerating the font.

Route A is chosen: quote names and weather labels are Chinese, and re-generating fonts on
each string change is a recurring tax.

## 7. Memory discipline

1. Pre-allocate LVGL pool, audio DMA (if enabled) and HTTP buffers at boot.
2. All network, storage and audio work happens in worker tasks.
3. Networking (STA) and provisioning (SoftAP) are separate modes and never run together;
   `wifi_radio_owner` enforces this by refusing the second claim. During provisioning the AP,
   DHCP and HTTP server share internal RAM, the tightest window in this project. The 13 / 31
   KiB figures come from an APSTA reference, so they bound this design rather than describe it.
   The resident networking service must be stopped before entering provisioning.
4. After each feature, record free heap and largest free block in the delivery report.
5. A second network source adds no task, stack or buffer. The worker fetches at most one source
   per iteration, so the 4-second stop budget keeps covering exactly one in-flight request and
   the TLS peak stays single-session.

Reference measurements from the `xiaonuo-jianlu` application on identical hardware and IDF
version: about 42 KB heap remaining with the Wi-Fi driver resident, about 58 KB required by
the NimBLE stack, about 33 KB steady-state heap in the audio + Wi-Fi + HTTP + UI combination,
and audio DMA buffers pre-allocated at boot after a freeze caused by late allocation. The
13 / 31 KiB SoftAP figures come from the `phoenixzhc` resource-budget record. Choosing SoftAP
over BLE has a side benefit: the provisioning path never loads NimBLE, so those 58 KB never
press on the same budget.

## 8. Phased plan

| Phase | Deliverable | Acceptance |
| --- | --- | --- |
| P0 | ESP-IDF 5.5.3 on the Linux host; `./tools/validate.sh` green on the untouched baseline | Build and host tests pass, merged image produced |
| P1 | Wi-Fi profile manager: NVS storage, preset seeding, boot iteration, state machine with host tests, SoftAP provisioning, status page | Reconnects and switches profiles automatically; presets seeded on first boot; phone can provision over the web form; host tests pass |
| P2 | Compile-time config, per-profile coordinates, SNTP, HTTPS client with bounded buffers, minimal JSON, weather page and offline snapshot; endpoint health page pending | Shows stale snapshot when offline |
| P3 | Stock page with eight rows and a host-tested polling scheduler | Correct data during trading hours |
| P4 | Polish: CJK font, sleep policy, battery readout, offline queue | Overnight battery measurement |
| P5 | AMD Radeon Cloud usage page: header injection, compile-time key, usage parser and formatters, multi-source worker, third ring page | The numbers match the console's Credits & Usage page; a missing or rejected key says so instead of showing an empty card; host tests cover parsing, formatting, display state and the per-source scheduling |
| P6 | Volcengine control-plane page: V4 request-signature module, read-only sub-user credential, Agent Plan quota and account balance sources, one new ring page | Plan windows and available balance match the Volcengine console; a missing or rejected credential, an unsubscribed account and a skewed clock each say so; host tests cover signature, parsing, display state and per-source scheduling |

P5 was added after the phases above, so its number is out of implementation order. It is
scheduled before P3: both need the same multi-source split, and P5 is the smaller slice, so it
proves the refactor on one endpoint before the stock page leans on it.

P6 was added on 2026-12-03 and is scheduled after P5 and before P4. It reuses the multi-source
split P5 introduced and adds the only new transport capability in this plan, a signed request
with a method and a body. It is ordered before P4 because it needs no font, no sleep policy and
no new asset: it is one page over two small signed requests. P6.1 through P6.6 are implemented
with host tests; P6.7 remains the device measurement.

Each phase is developed on its own topic branch and merged into the long-lived integration
branch. Delivery reports follow the upstream four-part format: Build, Host tests, Device tests,
Unverified.

## 9. Open questions

1. ~~Weather provider~~ Settled: **Open-Meteo** (no key), location from the active profile's
   coordinates (2026-11-01).
2. ~~Stock provider: keyless endpoint sufficient, or does the keyed API justify the extra
   provisioning work?~~ Settled 2026-11-17: **Tencent quotes** (`https://qt.gtimg.cn/q=`),
   keyless and unauthenticated; GBK `~`-delimited text, about 3 KB for eight symbols.
   Names stay out of the display buffer, which uses ASCII labels from `app_config`.
   See section 4.3 for the field indices, symbol fallbacks and polling cadence.
3. Audio: in scope this cycle or deferred to a later phase after the network stack is stable?
4. Endpoint probe list and whether mDNS discovery is enough without explicit ICMP targets.
5. How provisioning is entered: **settled - a long press on UP from the status page only.**
   Automatic entry was rejected: once a preset expires it would push the user into provisioning
   on every boot, and the status page already shows "no networks" plus the hold-UP hint.
6. Provisioning is **AP-only**, with no APSTA pre-check: a valid form is written and the device
   reboots, and the boot sweep verifies it. A wrong password is only discovered after that
   reboot; in exchange there is one interface to maintain instead of two. The heap headroom
   under AP-only provisioning has not been measured in this repository; see section 7.
7. SNTP is settled: TLS certificate validity needs a trustworthy clock, so the device syncs time
   after joining Wi-Fi. With an invalid clock it refuses to request rather than skipping
   certificate checks. Snapshots are written on content change or every 30 minutes, so the
   24 KB NVS partition is not worn out.
8. Config self-check is settled: boot validates the local config and logs each problem (Wi-Fi
   fields, coordinates, place, watchlist, duplicates, count limits). Weather values are bounded
   to +/-100 C and WMO 0-99, and a 2xx response that declares a non-JSON Content-Type is treated
   as a failure (a missing header falls through to the parser).
9. Does `GET /v1/usage` count against the per-minute allowance? The documentation says listing
   models does and does not say so for this endpoint. Either answer leaves six requests per hour
   far below every documented limit, so the open question changes documentation, not behaviour.
10. Whether the TLS chain for `developer.amd.com.cn` validates against the ESP-IDF certificate
    bundle is unverified until the device test. If it does not, the fix is a pinned CA
    certificate, never a skipped check.
11. Key rotation: rebuild and reflash is accepted for a single personal key. If that becomes a
    nuisance, the next slice is an NVS record plus a provisioning field, which then needs the
    same treatment as a Wi-Fi password.
12. A build without a key still shows the usage page, reading "Key not configured". Hiding it
    would make the ring order depend on the build, and the weather page already sets the
    precedent with "Location not set".
13. Usage is **not** persisted, settled 2026-11-14. The daily quota resets at 00:00 Beijing time,
    so an NVS copy read the next morning states a balance that no longer exists; the page would
    be reporting a number the user then acts on wrongly. It also removes a versioned layout, a
    generic blob store layer and the day-boundary arithmetic that existed only to decide when to
    hide that copy. Weather keeps its snapshot: it covers the wake-to-first-fetch gap, is marked
    `Offline - saved`, and a temperature from the previous night is still approximately true.
14. ~~P6 scope~~ Settled 2026-12-03: the Agent Plan quota snapshot and the account available
    balance only. Per-model detail, plan expiry, team seats, purchasing and Coding Plan are out
    of scope; section 4.6 records why each one is excluded.
15. ~~P6 credential model~~ Settled 2026-12-03: a read-only IAM sub-user AK/SK pair in
    `main/app_config.local.h`, both macros present or both absent, exactly like the AMD key.
    NVS storage and a provisioning field were considered and deferred; rebuilding and reflashing
    is the accepted rotation path, as item 11 records for the AMD key.
16. Which IAM action identifiers a sub-user needs for `GetAFPUsage` and `QueryBalanceAcct` is not
    stated in the public documentation, and team Agent Plan needs a `SeatID` that no published
    API returns. Both are console tasks before the sub-user is created; they do not block the
    firmware, which signs whatever credential it is given and reports a 403 or a 404 as its own
    state.
17. The rate limits for the two control-plane read actions are not published. The 10-minute
    cadence is orders of magnitude below every documented OpenAPI limit, so the open question
    changes documentation rather than behaviour, exactly like item 9.
18. ~~`Currency`~~ Settled 2026-12-03: the published balance response table omits it, but the
    measured response carries `"CNY"`. The page keeps `CNY` as the default and lets a present
    value override it; whether every account returns it remains a device-test observation.
19. The five-hour quota window refreshes five hours after the first request in the window, not
    on a wall clock, so `ResetTime` is the only honest source for the displayed clock time. The
    device test checks that the rendered time matches the console; a countdown would imply a
    fixed refresh rule the account does not have.

## 10. Evidence index

- Baseline capability contract and hardware facts: `README.md`, `docs/hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.md`
- Development rules: `AGENTS.md`, `docs/development/ai-guide.md`
- Environment and build: `docs/development/engineering/environment-setup.md`, `build-and-test.md`
- Wi-Fi implementation: `main/wifi_profile_service.c` (networking), `main/wifi_provision_service.c` (provisioning), `main/page_status.c` (status page)
- Networked application measurements: `docs/reference/noah-1106/xiaonuo-jianlu/README.md`
- Volcengine ARK control-plane and billing APIs, read 2026-12-03:
  `https://docs.volcengine.com/docs/zh/ark/get-afp-usage-api.md` (GetAFPUsage request, windows,
  fields), `.../ark/get-personal-plan-api.md` (GetPersonalPlan status and expiry),
  `.../ark/base-url-and-authentication.md` (control-plane access-key-only authentication),
  `https://docs.volcengine.com/docs/zh/billing-center/query-balance-acct-query-user-account-balance-information.md`
  (QueryBalanceAcct fields and the balance formula), and
  `https://docs.volcengine.com/docs/zh/api-signature-call-guide/signature-method.md` (V4 canonical
  request and chained HMAC-SHA256 steps). The published ARK API catalog is
  `https://arkdocs.tos-cn-beijing.volces.com/api-schema/index.json`.
- SoftAP resource budget: `docs/reference/phoenixzhc/softap-provisioning-and-resource-budget.md`
- Dependency inventory: `components/bsp/idf_component.yml`
- Fork workflow: `docs/fork-guide.md`
- AMD Radeon Cloud API, read 2026-11-10 against documentation last updated 2026-11-03:
  `https://amd-aim.github.io/radeon-cloud-docs/api/usage/` (endpoint, fields, points-versus-USD),
  `.../api/overview/` (base URL, gateway prefix, China-only), `.../api/rate-limits/` (per-key and
  per-account limits, reset at 00:00 Beijing time), `.../api/errors/` (401, 429, 502, two error
  envelopes)
