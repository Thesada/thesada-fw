# Failure modes: alert delivery (firmware)

`failure -> detection -> recovery` for firmware alert paths: fw -> Telegram (`lib/thesada-mod-telegram/`) and fw -> app over MQTT. A blank recovery cell is a gap.

## fw -> Telegram

| Failure | Detection | Recovery |
|---------|-----------|----------|
| Handshake out of internal heap beside the MQTT session | `telegram.send_failed status=-1 tls_err=-32512`, `status/telegram` `reason=tls` | From 26.12.4 a send closes the MQTT session first (`yieldTlsHeap`) only when the largest internal heap block is under 40000 B, with `tls.psram` on or off. With `tls.psram` on and a 40000 B PSRAM block it never closes it. After a close MQTT reconnects after the item, chats and webhook, up to 28 s per POST. The first failed send after boot or after a good one raises crit `telegram_failed` |
| Bot token rotated / invalid (401/404) | `telegram.send_failed status=401`, `status/telegram` `ok:false reason=http`, crit `telegram_failed` once | Fix the token (runbook). The app alert still arrives |
| TCP connect to api.telegram.org fails, or the handshake runs past 8 s (site uplink) | `status/telegram` `reason=tls tls_err=-1` | No retry. The next alert tries again. The app alert is not affected |
| Telegram chain moves to a root the board does not hold | `status/telegram` `reason=tls tls_err=-9984` (`-0x2700`, verify failed) | Upload the new root as `/telegram-ca.crt` and restart |
| Network down at send | `telegram.send_skipped reason=wifi_down`, `status/telegram` `reason=wifi_down`, crit `telegram_failed` once per break | No Telegram queue. The app alert still enqueues on the MQTT or cellular path |
| Low heap after the MQTT yield | `telegram.send_skipped reason=heap_low` (`TELEGRAM_HEAP_FLOOR_BYTES`) | Intentional skip, no retry, shows in `status/telegram` |
| More than four sends queued before `loop()` drains them | `telegram.send_skipped reason=queue_full` | The send is dropped. For `Telegram.broadcast` the app alert went out before the queue. A `Telegram.send` past the queue is lost. Lua `Telegram.send` and `broadcast` only queue, so a callback never waits on the network |
| Another TLS session holds a pin (enroll job, `net.http`) | `telegram.wait_tls_pin` | The item waits up to 60 s, then runs and logs `telegram.wait_tls_pin_expired` |
| MQTT reconnect after the Telegram drop stalls on a slow uplink | `mqtt.state_change ... reason=connection_lost tls_err=-26624` (10 s TLS write limit), usually at `mqtt.ha_discovery_published ... failed=N` | Reconnects on the normal backoff with the full retained set. Bench owb-debug lost about 1 in 4 reconnects this way on a WiFi link with modem sleep on (`wifi.power_save`) |
| Deep sleep right after a Telegram drop | `sleep.state_change ... reason=module_hold` | Sleep waits up to 120 s for MQTT to come back, so `sleeping` replaces the `online` the DISCONNECT left |
| No bot_token / not ready | `telegram.send_skipped reason=no_bot_token` / `reason=not_ready` | Config fix required |
| Bot-API MITM / no CA | `telegram.ca_missing sends=fail_closed` | **Fails closed** (client left unconfigured) - this is the fix for the old `setInsecure()` token leak |

## fw -> app (MQTT publish path)

| Failure | Detection | Recovery |
|---------|-----------|----------|
| Publish while MQTT down | `!connected()` in `publish` (`MQTTClient.cpp:909`) | Enqueue on ring for replay, or route to cellular forwarder if fallback active |
| Ring buffer overflow during outage | `Log::warn "Queue full - dropping oldest"` (`:1929`) | Drops oldest alert; newest kept (bounded queue 8) |
| Plain-text or severity-less payload on `<prefix>/alert` | App logs `alert parse failed` or `alert dropped: bad or missing severity` at warn and stores nothing | Publish `{"severity","code","message"}` JSON, as the rules example's `alert_json` does |

## Gaps

- **No Telegram retry.** A failed send stays failed. `status/telegram` and one crit `telegram_failed` per break show it, from 26.12.4. A send dropped at `queue_full` never reaches that point: it logs only `telegram.send_skipped reason=queue_full`, with no `status/telegram` update and no `telegram_failed`. Webhook failures are still log-only.
- **Webhook path uses `setInsecure()`** (`:92`) - unauthenticated TLS, MITM-exposed. Documented as intentional (may be self-signed/internal) but worth an explicit trust note.
- **Alert payload > 256 B silently truncated** into `char payload[256]` (`MQTTClient.cpp:371`).
- **No end-to-end delivery guarantee to the app.** QoS 0, publish return unchecked (`:874`, `:1957`); fire-and-forget, no app-level ack.

---

Related: [`mqtt.md`](mqtt.md), the app-side alerts failure-mode doc (ingest + notification), and [`../SECURITY.md`](../SECURITY.md).
