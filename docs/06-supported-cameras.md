# Supported cameras

GC3-FullFW runs on the **GNCC GC1** and **GNCC GC3** indoor cameras.

You don't need to know which board is inside. GNCC has shipped these cameras
with more than one internal board (e.g. Anyka AK3918EV330 and AK3918AV130); the
firmware **detects the hardware automatically** and installs the right way for
each. What matters is only that your camera is one of the models below.

## Identify your camera by its FCC ID

The **FCC ID** is printed on the label on the underside of the camera (and on
the box). If it matches one of these, the firmware runs on it:

| Camera | FCC ID |
| --- | --- |
| GNCC GC1 | `2A24P-GC1` |
| GNCC GC3 | `2A3PR-GC3` |

Multi-packs of the same model (e.g. GC3-2P, GC3-4P) carry the same FCC ID and
are the same camera.

> The installer also checks the hardware itself before writing anything and
> saves a full backup of the stock firmware to the SD card, so a camera it does
> not recognise stops safely without being changed.

---

> For how to install and update, see **[INSTALL.md](INSTALL.md)** (SD install
> card) and **[UPDATE.md](UPDATE.md)**. For flash layout, building from source
> and U-Boot recovery, see the other pages under `docs/`.
