# Experiments (not part of the product)

Everything in this folder is a **past experiment**. None of it is installed by the installer, and some of it is known
to be dangerous on the car. It is kept because the findings are useful and the code shows how the head unit was
explored. The development log in [docs/history/](../docs/history/) tells the full story.

Paths inside these files still point to their old places (`src/...`, `scripts/...`) and to private folders; expect to
adapt them before building anything here.

| Folder | What it was | Outcome |
|---|---|---|
| `hello-plugin/` | The first "Hello NBT" menu entry, used to learn the HMI plugin format | Basis of the current plugin (`src/idrive/aa_entry_plugin.cpp`). |
| `audio/` | Probes for playing sound through the head unit's audio inputs | Led to CarPlay's sound output. |
