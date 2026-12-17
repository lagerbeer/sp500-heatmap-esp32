# S&P 500 Heatmap on an ESP32-C3

A live, finviz-style market heatmap of all S&P 500 stocks, served from an ESP32-C3.
Tiles are sized by market cap, grouped by sector and industry, and coloured by today's % change.

![S&P 500 heatmap served by the ESP32-C3](docs/heatmap.png)

- **Heatmap:** `http://spheatmap.local/` (or the device IP)
- **Admin:** `http://spheatmap.local/admin` (user `admin`)

## Using the heatmap

| Action | How |
|---|---|
| Zoom into a sector, then an industry | Click any tile or industry label |
| Zoom back out | `Esc`, or click the breadcrumb in the top bar |
| Find a stock | Type in the search box (or press `/`): ticker prefix or part of the company name. `Enter` zooms to its sector |
| Full screen | ⛶ button or `F` |
| Wall display / kiosk | Open `http://spheatmap.local/?tv` (hides the search and buttons) |

The top bar shows the S&P 500 change (via the SPY ETF), whether the market is open, pre-market,
after hours or closed, and the number of advancing ▲ and declining ▼ stocks. Hover it to see the cap-weighted average.

Hatched tiles are **stale**: no fresh quote while the market is open (normally because of API errors).
The tooltip shows when each quote was updated and whether it came from the Yahoo backup.

## How data is fetched

- **Finnhub** (free key, 60 calls/min) is the main source. One call is made about every 1.1 s.
  The 100 largest companies are refreshed about every 4 minutes, and the other 400 about every 17 minutes.
- **Yahoo Finance** (unofficial, no key) is a backup. It is used when a Finnhub call fails or is rate-limited.
  You can turn it off on the admin page.
- **Market caps** come from Finnhub and are saved in flash. On the very first run, about 350 caps are fetched
  over roughly 15 minutes. Until then those tiles are shown at a placeholder size.
- When the market is **closed**, the device takes one full pass to pick up closing prices, then slows to one call every 30 s.
  Market hours follow NYSE holidays and early closes for 2026–2028. Extend `NYSE_HOLIDAYS` in `market.h` after that.

## Home Assistant

1. Install the **Mosquitto broker** add-on in Home Assistant, and set up the MQTT integration if it isn't already.
2. On the heatmap's admin page, under **Home Assistant (MQTT)**, tick the box. Enter your Home Assistant IP, port `1883`
   and a Home Assistant username and password. Then save.
3. A device called **S&P 500 Heatmap** appears under *Settings → Devices & services → MQTT*. It has these sensors:
   S&P 500 change, SPY price, weighted average change, advancers, decliners, top gainer, top loser, market status and quotes loaded.

The sensors update every 60 seconds. Topics are `<hostname>/state` (a JSON object) and `<hostname>/status` (online/offline).

## Remote access (outside your home)

The ESP32-C3 can't serve HTTPS, and its admin login is plain HTTP Basic auth.
**Don't forward a router port to it.** Use one of these instead. The heatmap uses relative links, so it also works
under a path prefix behind a proxy.

1. **Tailscale (easiest, private):** install the *Tailscale* add-on in Home Assistant and turn on
   *subnet routing* for `192.168.0.0/24`. Any device signed in to your Tailscale account can then open
   `http://<device-ip>/` from anywhere. Nothing is exposed to the internet.
2. **Cloudflare Tunnel (public URL with HTTPS):** install the *Cloudflared* add-on. Add an
   additional host such as `heatmap.yourdomain.com → http://<device-ip>:80`. Then protect it with
   **Cloudflare Access** (Zero Trust → Access → Applications → require your email).
   Do this at least for `/admin*`.
3. **Nginx Proxy Manager add-on:** add a proxy host pointing at `<device-ip>:80`, with a Let's Encrypt
   certificate and an access list. HTTPS then protects the admin password over the internet.

To show the heatmap in a Home Assistant dashboard, add a **Webpage card** with URL `http://<device-ip>/?tv`.
This works when Home Assistant itself is opened over http. Over https the browser blocks the http frame, so use options 2 or 3.

## Reliability features

- **Settings in flash (NVS).** They survive restarts, USB uploads and firmware updates.
- **Setup hotspot.** If Wi-Fi fails for 20 s, the device starts the hotspot **SPHeatmap-Setup**
  (password `heatmap-setup`) and redirects to the admin page. Every 10 minutes it tries the saved Wi-Fi again.
- **Factory reset:** hold the BOOT button for 5 s.
- **USB recovery console** (serial monitor, 115200 baud):
  - `config` shows the settings without revealing any passwords
  - `reset-admin` sets the admin password back to `admin` and keeps every other setting
  - `restart` restarts the device
- **Watchdogs.** The device restarts itself if:
  - the main loop hangs for 30 s
  - the data task stalls for 5 min
  - no API call succeeds for 30 min
  - Wi-Fi is lost for 10 min
  - free memory drops below 20 KB

  The reason is shown as "last restart" on the admin page.
- **Log.** The last 50 events are shown on the admin page. They can also be sent to a syslog server (UDP, RFC 5424).
- **Firmware updates from the browser.** In the admin page's **Firmware update** section, upload a `.bin` file.

## Building

Arduino IDE 2.x or arduino-cli, with the **esp32** core 3.x and the **PubSubClient** library.

| Setting | Value |
|---|---|
| Board | ESP32C3 Dev Module |
| USB CDC On Boot | Enabled |
| Partition Scheme | **Minimal SPIFFS (1.9MB APP with OTA/128KB SPIFFS)** |

Use the same partition scheme for firmware files you upload from the browser.

```
arduino-cli compile -u -p COM4 --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc,PartitionScheme=min_spiffs .
```

### Files

| File | Purpose |
|---|---|
| `SP500Heatmap.ino` | setup, main loop, watchdogs, Wi-Fi / setup hotspot |
| `fetch.h` | Finnhub + Yahoo polling task, demo mode, summary stats |
| `market.h` | NYSE hours and holidays |
| `mqtt_ha.h` | MQTT + Home Assistant discovery |
| `settings.h` | config and market caps in NVS |
| `applog.h` | log buffer + syslog |
| `web.h` | HTTP routes (pages, JSON, admin API, firmware upload) |
| `web/index.html`, `web/admin.html` | page sources → run `python tools/build_web.py` after editing |
| `web_assets.h` | generated, gzipped pages |
| `stocks.h` | generated stock list → `python tools/gen_stocks.py constituents.csv` |
| `tools/seed_caps.csv` | starting market caps for the generator |

### Updating the S&P 500 list

Download the latest `constituents.csv` from
`https://raw.githubusercontent.com/datasets/s-and-p-500-companies/main/data/constituents.csv`. Then run
`python tools/gen_stocks.py constituents.csv` and rebuild. Market caps for new symbols are fetched by the device.

## License

MIT, see [LICENSE](LICENSE). Market data comes from Finnhub and Yahoo Finance and is subject to their terms of use.
