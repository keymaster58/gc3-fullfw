# Supported cameras

GC3-FullFW runs on the **GNCC GC3** indoor camera.

The GC3 is sold under that one name, but GNCC has shipped it with more than one
internal board (e.g. Anyka AK3918EV330 and AK3918AV130). You don't need to know
which one you have — the firmware **detects the hardware automatically** and
installs the right way for each.

## Identify your camera by its FCC ID

The **FCC ID** is printed on the label on the underside of the camera (and on
the box). The GC3 has shipped under two FCC IDs; **both run the firmware**:

| FCC ID | Camera |
| --- | --- |
| `2A24P-GC1` | GNCC GC3 |
| `2A3PR-GC3` | GNCC GC3 |

(The `GC1`/`GC3` suffix is only part of the FCC identifier — it is **not** a
different product. Multi-packs such as GC3-2P / GC3-4P are the same camera and
carry the same FCC ID.)

> The installer also checks the hardware itself before writing anything and
> saves a full backup of the stock firmware to the SD card, so a camera it does
> not recognise stops safely without being changed.

---

> For how to install and update, see **[INSTALL.md](INSTALL.md)** (SD install
> card) and **[UPDATE.md](UPDATE.md)**. For flash layout, building from source
> and U-Boot recovery, see the other pages under `docs/`.
