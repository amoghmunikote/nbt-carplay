# Turn-by-turn in the instrument cluster and the head-up display

What the phone's navigation shows outside the main screen, per display, as of release 2026.12.14.44. The research
behind the 6WB is in [CLUSTER-HUDTERMINAL.md](CLUSTER-HUDTERMINAL.md) (German); the cluster's lists (calls, tracks) are
in [CLUSTER-LISTS.md](CLUSTER-LISTS.md).

## What each display shows

| Display | Shows | How to get it | Driven in |
|---|---|---|---|
| **6WB** cluster (the whole cluster is one display) | Arrow or roundabout with its exits, street, distance, a bar that counts down the last 300 m, the lane row, the road number as a sign (A blue, B yellow) | On by itself | F10, F07 |
| **6WA** cluster (a display between the dials) | Arrow or roundabout, distance and unit. The 6WA has no place for a street, lanes or a bar | On by itself | F10, F31 |
| **Head-up display with a 6WA**, F10 / F31 | The arrow. With iDrive's "HUD navigation" setting on it is in the HUD, off in the cluster, like BMW's own navigation | `hud-6wa` (below) | F31, F10 |
| **Head-up display with a 6WA**, F15 / F11 | Only every second arrow, no texts: this HUD takes the arrow from other buffers | Not in a release yet: [#10](https://github.com/valinet/nbt-aacp/pull/10) is being tested | - |
| **Head-up display with a 6WB** | Nothing yet | - | - |

Being tested, not in a release: distance, unit and street in the 6WA's HUD
([#53](https://github.com/valinet/nbt-aacp/pull/53)).

The arrows were redrawn in 2026.12.13.43 and the distance bar changed in 2026.12.14.44. Both were checked on a PC
against every maneuver type and roundabout angle, and have not been driven yet: if an arrow looks wrong in your car, a
photo and what the phone showed is all we need.

> **This fork:** the HUD mode from its earlier code is on by default, for a 6WA extended cluster with a head-up display
> (used in an F15). It replaces what the table above says for that car. On any other car create `hud-off` (see Options).

## Which apps send turns

| Phone | Sends turns | Does not |
|---|---|---|
| iPhone (CarPlay) | Apple Maps, Google Maps | Waze |
| Android (Android Auto) | Google Maps | |

The phone sends the maneuver, its distance and the street, nothing else. There is no speed limit in it, so the
cluster's speed limit display cannot be fed from the phone.

## When it shows and when it steps aside

- It shows while the phone guides, and goes when the route ends, the phone is unplugged or the phone sends nothing new
  for 15 s.
- While iDrive's own navigation guides, it draws into the same places. The plug-in sees that and leaves the cluster to
  iDrive for the next 20 s, again and again while iDrive draws.
- A Check Control message can take over the head-up display for a few seconds. Afterwards the arrow comes back with
  the next maneuver.

## 6WA or 6WB: how the plug-in tells

At each start `nbt_cluster` asks the cluster two questions (`src/android_auto/knob/cluster_detect.hpp`) and writes the
result to `/fs/ram3/nbt-cluster.log`:

```
[cluster] detected 6WA (FktIDs=1 C01=1 C04(17)=0, its op 15, after 3027 ms)
```

A 6WA answers the question about the 6WB's navigation area with an error (after up to 3.3 s); a 6WB answers with the
area's size, or not at all. If the line is wrong for your car, decide it yourself.

## Options

Files in `/var/opt/hmi/data/rw/NbtAndroidAutoRT/`, read at the start of the service. Create one over SSH with `touch`,
remove it with `rm`, then restart the head unit.

| File | Effect |
|---|---|
| `cluster-6wa` | The cluster is a 6WA, don't ask |
| `cluster-6wb` | The cluster is a 6WB, don't ask |
| `hud-off` | This fork draws into the HUD of a 6WA with a head-up display **by default** (arrow, distance, street; nothing in the cluster). Create this file on any other car, or to draw into the cluster instead |
| `cluster-off` | No turn-by-turn in the cluster or the HUD (the cluster's call and track lists stay) |
| `hud-6wa` | 6WA with a head-up display: the arrow is also drawn into the HUD. One line `0.63,60,51` in the file (scale, centre x, centre y) sizes and moves it; empty means those values |

## Reporting a problem

Say which cluster and HUD the car has, the phone and the app, and attach a photo plus the zip from **Save diagnostic
logs** in the installer, taken while the route is still running.

## For developers

All of it is the cluster's own drawing terminal on MOST: device 0x0101, FBlock 0x82, instance 00
(`src/android_auto/knob/nbt_cluster.cpp`). The shapes are one design for every display, fitted into each display's box
(`cluster_arrows.hpp`, host test `test_cluster_arrows_host.cpp`).

| Display | Arrow | Texts | Other |
|---|---|---|---|
| 6WB | Plane 0x1F, outline, box x 50..182, y 8..148 | Street 0x1A, distance 0x1B, unit 0x1C | Area 0x17, bar 0x35 (fkt 227, 255 = full), lanes 0x23, road sign 0x18 / 0x19 |
| 6WA | Buffers 0x05 / 0x06 swapped with fkt 20E, filled, box x 48..124, y 37..107 | Distance 0x03, unit 0x04 | Area 0x01 |
| 6WA HUD, F10 / F31 | Buffers 0x07 / 0x08, the 6WA arrow scaled 0.63 around 60,51 | Street 0x0C (21 characters), distance 0x10, unit 0x0D (#53) | Area 0x01 gates the HUD too |
| 6WA HUD, F15 / F11 | Buffers 0x04 / 0x05, filled polygons only | Street 0x0C, distance 0x10, unit 0x0D, in UTF-16 | Bar 0x13 (#10; reports in discussions 55 and 56) |

The F15 / F11 row is from two owners' reports and one owner's test of #10, not from a release.
