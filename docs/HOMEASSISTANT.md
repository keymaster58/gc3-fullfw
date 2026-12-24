# Home Assistant

GC3-FullFW integrates with Home Assistant two ways — use either or both.

## 1. MQTT (recommended) — a full device via auto-discovery

Set the camera's MQTT options (web UI → Motion, or `ipcd.conf`): broker host,
port, user/password and a base topic (default `gc3/motion`). Point them at your
Home Assistant MQTT broker. On connect the camera announces itself and Home
Assistant creates a **device** with these entities:

| Entity | Type | Notes |
| --- | --- | --- |
| Motion | binary_sensor | motion detected |
| Motion detection | switch | arm/disarm the motion **actions** (detection always runs) |
| Voice announcement | switch | spoken alert on motion |
| On-screen display | switch | OSD on/off |
| Motion threshold | number | trigger level in ‰ (1–1000) |
| Day/Night | select | auto / day / night |
| Announcement language | select | de / en / fr / es / it / nl |
| Motion level | sensor | live detector level (‰) |
| Wi-Fi signal | sensor | RSSI in dBm |
| Uptime | sensor | seconds since boot |
| Firmware | sensor | firmware version |
| Reboot | button | restart the camera |

The camera publishes an **availability** topic with an MQTT Last-Will, so Home
Assistant shows it *unavailable* when it is powered off or loses Wi-Fi, instead
of leaving stale values. Switch/number/select state is retained; the live
sensors refresh about every 30 seconds.

Topics: discovery under `homeassistant/…/<name>_…/config`, availability at
`<base>/availability`, commands at `<base>/<entity>/set`, state at
`<base>/<entity>/state`. `<name>`/`<base>` come from the camera name and MQTT
topic you set.

## 2. ONVIF — video + motion events

Add the camera through Home Assistant's **ONVIF** integration (or as a generic
camera via RTSP). You get the live stream and motion events (ONVIF Profile S).
Streams: `rtsp://USER:PASS@CAMERA:8554/main` and `/sub`; a still is at
`http://CAMERA/snapshot.jpg`. The login is the same user/password as the web UI.

## Tips

- For the video feed use ONVIF/RTSP; the MQTT side is for control and sensors.
- Everything is local — no cloud, no account.
