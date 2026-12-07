# Wrist AI Evo 1.0.16

Evo replaces the original Wrist AI with the Paper reading experience while preserving its application UUID and settings. The standalone Wrist AI Paper app is unchanged.

This version includes a dedicated read-aloud view and recovery for missing audio chunks on supported watches. Temporary TTS diagnostic uploads are disabled. Anonymous activity reporting remains optional.

## Historical Wrist AI documentation

# Wrist AI

> A flexible LLM client for Pebble smartwatches.

**Wrist AI** lets you talk to any Large Language Model directly from your Pebble. Speak your question, and the response appears on your wrist. Your phone acts as a silent bridge — no server, no cloud relay, no extra apps.

Works with OpenRouter (GPT, Claude, Gemini, Gemma, Llama, Qwen, and more), AIHubMix, or your own custom API endpoint.

![Platforms](https://img.shields.io/badge/platform-Basalt%20%7C%20Chalk%20%7C%20Diorite%20%7C%20Emery%20%7C%20Flint-blue)
![License](https://img.shields.io/badge/license-CC%20BY--NC%204.0-green)

---

## Features

- **Voice Input** — Uses Pebble's built-in dictation. Press SELECT to speak, or optionally start listening automatically when Wrist AI opens.
- **Touch Navigation (Emery; Flint compile-compatible)** — Every page is full-screen, including Home, dictation review, Menu, Settings, Models, ToDo & Notes, Archive, Item Actions, Controls and Volume. Home fills the display with its theme; there are no inset page cards or black borders. Replies retain a full-width white reading page with arrow-safe text gutters. A recognized horizontal swipe triggers a consistent 190ms fixed-speed transition to Menu on the right or ToDo & Notes on the left; pages never track raw finger displacement. Header chevrons and edge swipes return to the originating Home or reply, and the Home gesture hints stay visible. Double-tap Home or a reply to speak, drag replies and lists vertically, and tap rows directly. Every physical-button control remains available. Flint hardware verification is pending.
- **Multi-Model Switching** — Configure up to 5 models and switch between them directly from your watch. No need to open settings.
- **Multi-Conversation** — Manage up to 20 concurrent chats. The LLM auto-generates a smart title for each conversation. Switch between them from the watch menu with full context preserved.
- **AIHubMix Support** — Select AIHubMix in Config and use any model ID from its OpenAI-compatible gateway with a standard AIHubMix key.
- **Custom API Support** — Use OpenRouter out of the box, or point the app to your own backend / local model server with a custom API URL.
- **Conversation Export** — Export any conversation as a structured JSON file (with messages, timestamps, and model info) from the config page.
- **Font Size & Bold** — Choose from three text sizes (Normal / Large / Extra Large) and toggle bold text for better readability on your wrist.
- **"Surprise Me" Toggle** — Long-press DOWN for a random prompt, or disable it in settings if you prefer to avoid accidental triggers.
- **Text-to-Speech (Emery; experimental on Pebble 2 Duo)** — Long-press DOWN on a reply to have it read aloud via Google Cloud TTS, with automatic Chinese/English voice detection. Emery uses 16 kHz μ-law transport, native 16-bit playback, gentle mastering and sentence de-clicking. Duo remains on the conservative 8 kHz path. *Beta.*
- **Multi-Day Health Context** — Optionally include 1, 3, or 7 days of steps, activity, distance, calories, heart rate, sleep, and deep sleep in the AI's context. Off by default. *Beta.*
- **ToDo & Notes** — Create up to five items in one request. Press DOWN from the home screen to complete, reopen, delete, or return to the conversation that created an item. Completed items move to a 50-item Archive.
- **Config ToDo & Notes Management** — View, edit, complete/reopen, and delete local ToDo & Notes from Config.
- **Todoist Two-Way Sync** — Untimed ToDo & Notes and timed Timeline events synchronize directly with Todoist. Wrist AI syncs on launch, every five minutes while open, after local mutations, and through optional background Wakeups.
- **Selectable Theme** — Keep themes random or fix Orange, Violet, Indigo, Cobalt, Oxford Blue, Red, or Deep Gray across Home, headers, and menu selection.
- **Strong Local Reminders** — Explicit strong-reminder requests use one of seven persistent watch Wakeup slots and a longer vibration pattern; the eighth Wakeup slot is reserved for optional Todoist synchronization.
- **Timeline Reminders** — Create, update, and remove timed reminders, date-only all-day events, and batches of local Pebble Timeline events through natural-language conversations and Todoist synchronization. Requires a compatible Core Devices companion app. *Beta.*
- **Location Context** — Optionally include your approximate GPS location (reverse-geocoded to city name) in the AI's context. Off by default. *Beta.*
- **Web Search** — Optionally let models search the web for up-to-date information (OpenRouter only, on by default). Links and source URLs are removed from watch replies and TTS. *Beta.*
- **Cross-Platform** — Supports all Pebble hardware including Pebble Time Round (Chalk) with fully optimized centered layouts.
- **Serverless & Private** — Your phone talks directly to the configured AI, TTS, and optional Todoist APIs. Conversations and integration mappings are stored locally in the Pebble companion app. No Wrist AI backend is required for chat. An optional anonymous daily activity ping can be disabled in Config → Privacy.
- **Organized Config Page** — Warm orange-and-purple settings cards group connection, AI behavior, watch experience, health/planning, TTS, conversations, and destructive actions.

---

## Compatibility

| Platform | Watches |
|----------|---------|
| **Basalt** | Pebble Time, Pebble Time Steel |
| **Chalk** | Pebble Time Round |
| **Diorite** | Pebble 2, Pebble 2 HR |
| **Emery** | Pebble Time 2 |
| **Flint** | Pebble 2 Duo |

---

## Setup

1. **Install** — Sideload the `.pbw` file via the Pebble app, or install from the Rebble Appstore.
2. **Configure** — Open app settings in the Pebble mobile app.
3. **API Key** — Get a key from [OpenRouter](https://openrouter.ai) and paste it in. Or switch to Custom API mode and enter your own endpoint URL.
4. **Add Models** — Add model identifiers (e.g., `google/gemma-3-27b-it`) to the model list.
5. **Start** — Launch the app on your watch and press SELECT to begin.

---

## Button Controls

| Button | State | Action |
|--------|-------|--------|
| **SELECT** (short) | Idle | Start voice dictation |
| **SELECT** (short) | Response | Return to main screen (ready for follow-up) |
| **SELECT** (short) | TTS playing (Emery/Flint) | Stop reading aloud |
| **SELECT** (long) | Any | Start a new conversation |
| **UP** (short) | Response | Scroll up |
| **UP** (short) | TTS playing (Emery/Flint) | Scroll up without animation |
| **UP** (short) | Other | Open chat list menu |
| **UP** (long) | TTS playing/loading (Emery/Flint) | No-op with double vibration |
| **UP** (long) | Other | Open chat list menu |
| **DOWN** (short) | Response | Scroll down |
| **DOWN** (short) | TTS playing (Emery/Flint) | Scroll down without animation |
| **DOWN** (short) | Idle/main screen | Open ToDo & Notes |
| **DOWN** (long) | TTS playing/loading (Emery/Flint) | No-op with double vibration |
| **DOWN** (long) | Idle | Send a random "Surprise Me" prompt (can be disabled in settings) |
| **DOWN** (long) | Response (Emery/Flint) | Read the current reply aloud |

## Touch Controls

Available when TouchService is enabled on Emery. Flint is included as
compile-compatible pending physical-watch verification:

| Gesture | State | Action |
|---------|-------|--------|
| **Double-tap Wi or reply** | Home or reply | Start voice dictation / continue chat |
| **Swipe left** | Home or reply | Open Menu |
| **Swipe right** | Home or reply | Open ToDo & Notes |
| **Swipe right** | Menu page | Return to Home or the originating reply |
| **Swipe left** | ToDo & Notes page | Return to Home or the originating reply |
| **Tap a header chevron** | Full-screen menu | Return to the previous page |
| **Edge-swipe right** | Other secondary page | Return to the previous page |
| **Drag vertically** | Reply, review, menu, or list | Scroll directly with bounded inertia |
| **Tap a row** | Menu or list | Open or execute the row |
| **Tap Re-record / Send** | Dictation review | Repeat dictation or send |
| **Tap TTS / STOP** | Reply | Start or stop speech |

### Chat List Menu

Accessible via UP or a left swipe from Home:

- **New Conversation** — starts a clean conversation
- **Current Model** — opens the model select sub-menu
- **Settings** — contains Web Search, Volume (Emery/Flint), and Controls
- **Surprise Me** — shown when enabled in Config
- **Chat History** — resumes a previous conversation with full context

ToDo & Notes is intentionally separate from Menu: swipe right from Home or
press DOWN to open it directly.

### Model Select

- Lists all configured models (up to 5)
- Active model is marked with a dot indicator
- Tap any model to switch instantly (conversation history is preserved)

---

## Architecture

```
[Pebble Watch]  <---- Bluetooth ---->  [Phone (PebbleKit JS)]  <---- HTTPS ---->  [OpenRouter / Custom API]
```

| Component | Language | Role |
|-----------|----------|------|
| `src/c/mdbl.c` | C (Pebble SDK 3) | Watch UI, animation state machine, AppMessage handling |
| `src/pkjs/pebble-js-app.js` | JavaScript (ES5) | API calls, conversation storage, config, chunked Bluetooth transfer |
| `config/index.html` | HTML/CSS/JS | Settings page (hosted on GitHub Pages) |

The watch communicates with the phone over Bluetooth using Pebble's AppMessage protocol. Long responses are chunked into ~256-byte segments and reassembled on the watch. Emery TTS uses one-byte μ-law transport decoded to native 16-bit audio; Flint uses 8-bit PCM. Both use watch→phone flow control. ToDo & Notes, chats, Memory.md, Timeline/Todoist mappings, the incremental sync token, and the durable offline outbox are stored phone-side; strong reminder and Todoist sync Wakeups are persisted on the watch.

---

## Version History

### v1.6.1
- **Reply chunk fix** — Long Emery replies no longer clip whole render segments: the segment budget grows to 16, splits stay near the 192-byte target, every segment reserves its final glyph baseline, and the single-layer fallback now uses its measured height instead of a fixed 2,000px frame.
- **Full-screen pages** — Home, dictation review and all menus use the whole display. The fixed-speed horizontal transitions and edge/swipe back gestures remain, as do the always-visible Home gesture hints.
- **Notes display reliability** — English titles retain the letter `n`; line breaks and pipe characters cannot split snapshot records. Chinese titles truncate on UTF-8 boundaries. Notes and Archive refresh independently after snapshots arrive during Item Actions.
- **AIHubMix provider** — Config now offers OpenRouter, AIHubMix and Custom API modes. AIHubMix uses `https://aihubmix.com/v1/chat/completions` with Bearer authentication and supports an optional build-time APP-Code header.
- **Anonymous active-user count** — An optional daily heartbeat records only a random install ID, app version and watch platform. Chat, prompts, health, location, keys and account identity are never sent. Users can disable it in Config → Privacy. See `analytics/README.md` for the self-hosted Cloudflare Worker.

### v1.6.0
- **Spatial touch UI** — Home, Menu and ToDo & Notes use floating rounded cards with direction-correct fixed-speed transitions; replies use a wider dedicated reading page with compact navigation chevrons outside the text area.
- **Complete touch workflow** — Emery supports Home shortcuts, edge-back navigation, direct list scrolling and row selection, reply/review scrolling, visible review actions, and touch TTS controls. Flint is compile-compatible pending hardware verification.
- **Discoverable controls** — The first three touch-enabled launches show compact gesture hints, while the on-watch Controls page keeps the full reference.
- **Button-safe compatibility** — Basalt, Chalk, and Diorite retain their existing behavior, and every physical-button path remains available on touch watches.

### v1.5.4
- **Multi-event Timeline reliability** — Explicit voice requests containing several clock-based events preserve every event and accept clock-only times as the next local occurrence.
- **Mixed object commands** — One sentence can independently create untimed ToDo/Note objects and dated Timeline events without dropping or merging either type.
- **Dictation-safe ToDo & Notes** — Common speech-to-text variants such as `代办` and explicitly spoken titles use a validated local recovery path.
- **Faster responses** — Short watch replies use bounded output and avoid extended Gemma reasoning; high-confidence structured commands skip unnecessary planner calls.
- **Faster TTS startup** — Playback begins when the first sentence is ready and uses a shorter initial watch buffer.

### v1.5.2
- **Reliability audit fixes** — Strengthens natural-language routing for ToDo & Notes, Memory and Timeline in both English and Chinese.
- **English safety** — English requests are guarded against Chinese visible replies, stored item titles, Timeline Pin fields and Memory values.
- **Pebble Health sleep fix** — Latest sleep analysis now prefers exact sleep intervals when Pebble aggregate totals disagree with the Health UI.
- **All-day Timeline fix** — Date-only all-day events stay visible through the day while Notes and Todoist keep date-only semantics.
- **Timeline-linked Note updates** — Editing an open Timeline-linked item now refreshes the local Pin/map when safe.
- **Memory fallback** — Local fallback now handles English month-name birth dates and simple English/Chinese preference facts if the model misses the hidden memory command.

Current implementation handoff and the v1.5.2 audit baseline are in
[`CODEX_HANDOFF.md`](CODEX_HANDOFF.md) and
[`V1.5.0_FULL_AUDIT_REPORT.md`](V1.5.0_FULL_AUDIT_REPORT.md).

### v1.5.0
- **ToDo & Notes** — DOWN opens active items plus a compact Archive entrance. Items can be completed, reopened, deleted, or returned to their originating conversation; the latest 50 completions are retained.
- **Timeline-linked ToDo & Notes** — Actionable Timeline requests can create one linked TODO without duplicating the event. Ordinary appointments are stored as Event items and projected to Timeline.
- **Todoist Sync** — Optional direct synchronization uses persistent task IDs, an offline mutation queue and incremental reads. It runs on launch, every five minutes while Wrist AI remains open, after local mutations, and through optional 30-minute/1-hour/3-hour Wakeups. Status appears below the conversation title; an enabled integration without a token shows `Set up Todoist`.
- **On-watch Controls Guide** — The UP menu includes a Pebble-style reference for every contextual short/long-press action. It can be hidden from Config after onboarding.
- **TTS De-clicking** — Emery high-quality audio now uses a smoothed noise gate, envelope compression, gentle high-frequency smoothing and six-millisecond sentence fades to reduce isolated crackle and μ-law grain.
- **Strong Local Reminders** — Explicit strong-reminder requests use up to seven watch Wakeup slots with a longer vibration pattern; one slot is reserved for optional synchronization.
- **Exact Sleep Intervals** — Supplies the LLM with real sleep/deep-sleep start and end times instead of aggregate minutes alone.
- **Launch-aware Timeline Integration** — Recognizes Timeline actions and launch codes, restores the Event's original conversation when available, and preserves Event context.
- **Long-term Memory** — Stable personal facts such as a birth date, identity,
  durable preferences and long-term goals are routed exclusively to a compact
  local `Memory.md`, never shadow Notes. Config can review and safely edit the
  Markdown document.
- **Simplified Chinese Normalization** — Converts Dictation and LLM text from Traditional to Simplified Chinese before display, storage, title generation, Timeline parsing, and TTS.
- **Smaller Chinese Replies** — Reply text now uses the same 14/18/24 size ladder as the question area instead of the former larger 18/24/28 ladder.
- **Dictation Review and Recovery** — After recognition, SELECT sends, DOWN re-records, and BACK cancels. Unexpected system aborts such as notification interruptions retry Dictation once.
- **Reply Header Spacing** — Adds fixed space below the TTS hint so it no longer touches scrolled response text.
- **Unified Theme Headers** — Settings, ToDo & Notes, item actions, Dictation review, and replies use compact bold headers colored from the Home theme instead of decorative stripes.
- **Reliable Direct TODO Creation** — Explicit named requests have a deterministic fallback when the model omits the hidden Note control block.

v1.5.0-era App Store copy and the 720×320 banner are stored in
[`store-assets`](store-assets/). The full bilingual change list is in
[`V1.5.0_RELEASE_NOTES.md`](V1.5.0_RELEASE_NOTES.md).

### v1.4.0
- **Multi-day Health and Sleep** — Send 1, 3, or 7 days of activity, calories, heart rate, sleep, and deep-sleep history to the selected LLM.
- **Listen on Launch** — Optional one-shot automatic dictation when Wrist AI opens; the recognized question is sent directly to the LLM.
- **Pebble Timeline** — Create local Timeline events through conversation, including relative times, notification reminders, and up to five events in one request. Core Devices' local insert/delete bridge is used for Todoist updates and removals.
- **Timeline boundary** — Core Devices exposes local insert/delete bridges, but no local Timeline list API. Wrist AI can manage Timeline pins it created and saved locally; events from other apps remain outside its local index.
- **Pebble 2 Duo TTS** — Added conservative experimental Flint support. Disabled by default and not yet validated on physical Duo hardware.
- **Safer TTS Volume** — The watch menu remains 10%–100%, while current hardware output is capped at 50% to avoid high-volume clipping.
- **Improved Readability** — Replaced overly bright filled backgrounds while preserving the orange and purple visual style. Reply and menu pages keep their existing appearance.
- **Cleaner Web Search Replies** — URLs, domain names, source lists, and numbered citations are removed before display, storage, and TTS.
- **Config and Export Fixes** — Fixed iOS PKJS loading, bypassed stale Config WebView caches, and exported JSON with explicit UTF-8 encoding for Chinese text.

### v1.3.0
- **Text-to-Speech** — Read AI replies aloud on Emery (Google Cloud TTS, auto Chinese/English). Long-press DOWN to read; short-press SELECT to stop. TTS volume is selected from the watch UP menu (`Volume`, 10%-100%); current logical 100% maps to 50% hardware output. Config provides speaking rate and Emery high-quality/standard mode. *Beta.*
- **Health Context** — Optional toggle to include daily steps and active minutes in AI context. Off by default. *Beta.*
- **Location Context** — Optional toggle to include approximate GPS (reverse-geocoded to city name) in AI context. Off by default. *Beta.*
- **Web Search** — Optional toggle to let models search the web for current information (OpenRouter only, on by default). Configurable from the config page or the watch menu. *Beta.*
- **Reply starts at top** — Replies now scroll to the top so you read from the beginning, instead of jumping to the bottom.
- **Speaking rate** — Adjustable TTS speed (0.75× / 1.0× / 1.25× / 1.5×) from the config page.
- **Bug fixes** — Fixed TTS error messages corrupting AI replies and freezing buttons; removed the "Voice" API mode trap that hid the API key field; cleaned up residual "Surprise" display when sending fails; aligned TTS audio length with on-screen text length; rounded active minutes (<60s no longer counts as 0); added TTS loading indicator; fixed `atob` not available in PebbleKit JS; fixed TTS request failing when outbox was busy.
- **Pre-release hardening** — Declared `health` capability (health data was silently failing without it); added TTS cancel protocol so Stop actually stops; TTS HTTP/network errors now surface to the user; TTS watchdog prevents permanent button freeze if a message is dropped; health data now correctly reports legitimate zero values; TTS playback stays controllable until audio fully drains.
- **TTS audio engine overhaul** (real-device tuning) — Replaced 4-bit ADPCM, switched volume control to Pebble's speaker API, uses a 35KB Emery ring buffer with PAUSE/RESUME watermarks, large packets for reliable iOS background delivery, and guarded non-animated scrolling during playback. Emery high-quality mode adds 16 kHz μ-law transport and native 16-bit output. Reference implementation: [Pebble_Gemini](https://github.com/ericlmccormick/Pebble_Gemini).

### v1.2.0
- **Font size settings** — Choose Normal, Large, or Extra Large text in the config page
- **Bold text toggle** — Make response text bold for better readability
- **"Surprise Me" toggle** — Disable the long-press DOWN random prompt in settings
- **Improved Export button** — Better readability with darker background and clearer label

---

## Known Limitations

- Dictation language is determined by the phone-side Rebble voice service; the app cannot set it. Display of non-Latin scripts depends on the watch's installed language pack.
- Text only — no images or emoji rendering on Pebble's display
- Conversation content is not persisted on the watch after restart (full history lives on the phone)
- TTS is stable on Emery and experimental on Pebble 2 Duo (Flint). Emery uses 16 kHz μ-law/16-bit playback; Flint uses conservative 8 kHz PCM. On extreme Bluetooth jitter, minor word-level chop may still occur. Menu volume remains 10%-100%, while code caps hardware output at 50%.
- Timeline notifications depend on the watch's notification, vibration, and Do Not Disturb settings. Timeline reminders are not Pebble system alarms and do not provide alarm snooze behavior.
- Pebble 2 Duo TTS remains disabled by default because physical Duo playback has not been validated.

---

## Building from Source

Requires the [Rebble SDK / pebble tool](https://developer.rebble.io), or use [CloudPebble](https://cloudpebble.repebble.com).

```bash
pebble build
pebble install --phone 192.168.x.x
```

---

## Support

If you find this app useful, consider buying me a coffee:

https://www.paypal.com/paypalme/Asterwyn

---

## License

[CC BY-NC 4.0](LICENSE) — Free for personal and non-commercial use.
