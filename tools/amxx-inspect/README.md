# amxx-inspect

Read-only dumpers for compiled `.amxx` plugins. Pure Python 3, standard library only, no server access.

| script | what it prints |
|---|---|
| `amxx_natives.py <file.amxx>...` | every native the plugin imports, then the `dodx_*` subset |
| `amxx_strings.py <file.amxx>...` | version-, sha- and build-time-shaped strings, including AMX unpacked (one cell per char) strings |
| `amxx_diff.py <a.amxx> <b.amxx>` | natives and publics present in one build and not the other |

Typical use: before staging a plugin, diff it against the copy pulled off a live host to see whether it calls a native the fielded module does not export.
