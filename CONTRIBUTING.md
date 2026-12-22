# Contributing

Thanks for wanting to help! This project started as one person's experiment on one car. It gets better with every
car, phone and pair of hands. Discussions and pull requests are welcome in **English or German**.

Questions or suggestions that do not fit a discussion: **androidauto.nbt@proton.me** (also PayPal for donations).

## Where to report what

Only maintainers open issues: each issue is a confirmed bug or an agreed change, ready to work on. Everything else
starts in [Discussions](../../discussions):

- **A bug**: [Bug Reports](../../discussions/new?category=bug-reports), with the steps to reproduce it. A maintainer
  turns it into an issue once it is confirmed. Many problems turn out to be the car's coding or setup; those get an
  answer in the discussion.
- **How a release works on your car**: [Compatibility Reports](../../discussions/new?category=compatibility-reports).
- **A feature idea**: [Ideas](../../discussions/new?category=ideas).
- **A question**: [Q&A](../../discussions/new?category=q-a).

## Ways to help

- **Test on your car** and report the result, good or bad, in
  [Compatibility Reports](../../discussions/new?category=compatibility-reports). "Works on my F30 from 2015" is
  valuable information too.
- **Fix bugs or add features** (see below).
- **Improve the documentation**: setup steps that were unclear to you are worth a pull request.

## Where help is needed

1. **Build automation.** `scripts/build_all.py` builds everything with the QNX toolchain, CI on each push (see
   [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)).
2. **Other cars and NBT software levels**, and possibly NBT Evo (different DSI library).
3. **Signed release builds** (Windows code signing, macOS notarization).
4. **Lane guidance** in the cluster has not been seen with a real phone yet.

## Before you start

- Get an overview first: [src/README.md](src/README.md) shows which source file becomes which program on the head unit.

- To build anything for the head unit you need the **QNX SDP 6.5.0** toolchain for Windows. You can download it from
  QNX; the setup is in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md#the-local-folder).

- Read the safety rules in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md#safety-rules-learned-the-hard-way). Some
  experiments restart the head unit; a few rules keep the car usable.
- For larger changes, start a discussion in [Ideas](../../discussions/new?category=ideas) first so we can agree on
  the approach.

## Pull requests

- Keep each pull request focused on one change and describe **how you tested it** (VM, car model, phone).
- Say clearly what was verified on a real car and what was not. "Builds in the VM, not tested on a car" is fine.
- Code style: follow the surrounding code. C/C++ for QNX 6.5 (gcc 4.4, `-std=gnu++0x`, no exceptions/RTTI in the
  plugin), Python 3 for tools, PowerShell 5.1 compatible scripts. Shell scripts for the car use plain `sh` with LF line
  endings.
- By contributing you agree that your contribution is licensed under the project's
  [PolyForm Noncommercial License 1.0.0](LICENSE).

## Never commit

- Passwords, private SSH keys, `known_hosts` files of your car.
- Libraries, binaries or firmware dumps from the head unit (BMW, Harman, NVIDIA, Cinemo) or the QNX SDP.
- Logs or screenshots that show your VIN, phone numbers, contacts or locations. Check diagnostic ZIPs before you attach
  them publicly.

`local/` and `build/` are ignored by git for exactly these files.
