# tools/release

| File | Contents |
|---|---|
| `make_release.py` | Assembles the package a player installs from: programs, kit, steps, Python, compiler and shader tools; refuses a file of the game or one with a path of the builder's PC (`docs/dev/reference/release-package.md`) |
| `licences.py` | Collects the licence text of every third-party component the package carries (`docs/dev/reference/release-package.md#the-licence-texts`) |
| `texts/` | Upstream licence texts of what the build has no text of; its README names each source |

Tests: `tests/test_release.py`.
