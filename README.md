# Xenosaga Episode I – PC port, Windows HD fork

This is a fork of [xenosagaport/xenosaga-ep1-port](https://github.com/xenosagaport/xenosaga-ep1-port). Branch
`hd-main` adds a Windows build and the game side of
**[Xenosaga Episode I HD](https://github.com/mathisto/xenosaga-hd)**, whose README has the project's status, history and build
steps. **Start there.** We stopped work on 18 December 2026; the fork stays up for anyone who wants to continue.

What `hd-main` adds on top of upstream `665afc1` (`git diff 665afc1..hd-main` shows all of it):

- the Windows build of the game and launcher ([pc/windows/README.md](pc/windows/README.md));
- a recorder that sends each 3D scene and the 2D drawing commands to the HD renderer through shared memory;
- widescreen at any shape, with the HUD placed for it;
- first-run checks of the disc, the graphics card and free space, and the steps that build HD text and textures;
- a deterministic test mode ([pc/README.md](pc/README.md)) and scripted playtests (`tools/playtest`);
- fixes for crashes and hangs in the A.G.W.S. battles, the casino and the game-over screen. Branch
  `upstream-fixes` holds the ones that are not about HD, as separate commits on `665afc1`.

Our changes are GPL-3.0-or-later, like the port, and include no game data. The PS2 build still comes out byte for
byte (`ninja gate`). Like the projects below, they were written with AI assistance.

The rest of this file is upstream's README.

---

# Xenosaga Episode I – PC port (source)

> **This is not the Xenosaga Episode I decompilation.** It is a native PC port
> built **on top of** the decompilation by **[OpokXeno](https://github.com/OpokXeno)**
> and its contributors: **https://github.com/OpokXeno/xsg-i-decomp**.
> All credit for the decompiled game code goes to them. Please send
> decompilation questions and contributions there, not here.

The history of this repository is the decompilation's own history (unchanged,
with its original authors), followed by one commit that adds the PC port:
`pc/` (the PC layer: renderer, audio, input, movies, Event Theatre, launcher),
`xmod/` (options such as difficulty and battle speed) and small hooks in
`src/`. `git diff 6e222e2` shows everything the port adds.

The decompilation's original README is kept as [README-decomp.md](README-decomp.md).
The port's own documentation is in [pc/README.md](pc/README.md).

**No game data is included.** You need your own legally obtained NTSC-U disc;
the parts of the game the port needs are read from it at start-up.

**Built with AI.** The port was written with AI assistance (Claude, by
Anthropic, through Claude Code). The decompilation is also developed with AI
assistance.

Ready-to-play Linux builds (one launcher for Episode I and II) are at
https://github.com/xenosagaport/xenosaga-trilogy-port.

## License

The PC port's own code is free software: you can redistribute it and/or modify
it under the terms of the **GNU General Public License, version 3 or (at your
option) any later version**. See [LICENSE](LICENSE). Copyright (C) 2026
xenosagaport. This covers:

- everything under `pc/` and `xmod/`, and `tools/mod/`;
- the PC port's additions and changes to `src/` (the hooks added in the port
  commit; see `git diff 6e222e2`).

Not covered by this licence:

- **The decompilation itself** (everything from the OpokXeno history up to
  commit 6e222e2): it has no licence file of its own and remains its authors'.
  Ask them about using it.
- Third-party files with their own licences: `pc/src/stb_image.h` (public
  domain / MIT), the Noto Sans glyphs in `pc/src/pc_theatre_font.inc` and the
  launcher font (SIL Open Font License 1.1).
- Xenosaga itself, its game data and its trademarks.

Xenosaga is a trademark of Bandai Namco Entertainment; the games' rights
belong to their owners. This is an unofficial fan project.
