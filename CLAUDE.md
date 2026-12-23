# Jedi Starfighter XBE Recomp: notes for Claude sessions

An experiment: Star Wars Jedi Starfighter on Xbox XBE Recomp (TGP482's
toolkit, MIT, copied into `sdk/`) instead of xboxrecomp, to compare with
wootbeer/jsfrecomp. Windows only for now; porting to other systems later if
it proves worth it. **Start each session by reading `docs/STATE.md`.**

## Rules

- **Nothing from the game is committed**: no XBE, ISO, extracted files,
  generated code (`generated/`), screenshots or captures. `config/game.toml`
  (addresses of XDK functions and data, as the toolkit's own ports commit)
  and `sdk/xdk/4361/` (layouts, signatures: lengths and masked hashes) are
  the exceptions. No personal names, paths or emails. Check `git status`
  before every commit.
- **Never edit generated code.** Fix the config, `sdk/` (list every change
  to it in `docs/STATE.md`, to send upstream) or override in `src/game/`
  (`X86_FUNC(sub_XXXXXXXX)`, original as `__imp__sub_XXXXXXXX`).
- `sdk/xdk/4361/layout.toml` is upstream's (addresses in its comments are
  Burnout's), each value checked in Jedi Starfighter's own code. Prove any
  value added or changed there the same way; none copied from another XDK.
- jsfrecomp (`docs/jsf-facts.md`, its hooks' addresses) is our own and may
  be used; other third-party projects (Cxbx-Reloaded, xemu): facts only.
- Accuracy over speed; minimal fixes explained in commit messages.
- Keep `docs/STATE.md` to one page.

The owner tests on Windows (PowerShell).
