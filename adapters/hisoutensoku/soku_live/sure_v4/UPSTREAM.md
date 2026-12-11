# Soku Sure observation adapter

Source snapshot from `soku_replay_lab/AI_SURE`, with the repository's MIT license included alongside it. The adapter directory was untracked in its source checkout, so individual SHA-256 sums identify the pinned inputs. The originating `soku-adapter.exe describe` reports `th123` 1.10a, schema `soku110a-youmu-v4`, SHA-256 `8928bcd2effaa3ba19cdc3ae3d31a48fec9dcf4bc091549c6be5048dbeb95b34`.

| Upstream path | Upstream SHA-256 |
| --- | --- |
| include/adapter.hpp | c0f5b90c6dec06e032ea423d80df178b3803a1df927a82c744f50e7156879ffd |
| include/combat_field.hpp | 67c8d5847e9610373308f193d77ff3ee9b6118eccbbce67abf8281cc3be1aaf0 |
| include/entity_fields.hpp | ba6403f4f011c7ec9651c2e9ed7f493decd9d145e516b71167c322358af67b29 |
| src/sdk_hud.hpp | d82d50dcd4dbe1f7559528dc393451e8cc8b8143074b54fe06efde43ed01ea10 |
| src/sdk_field.hpp | b51f36f85546dec6f5769bbe7c6da40f2cfe62fddfed8be8a9ed5be1b4faea2b |
| src/stock/controllers.hpp | e9d2b5a6b02ed5860e0ed8cc5c1b9dbd2dfd1cf1ed978594989dcaed952bf187 |
| src/adapter.cpp | 8040cc2dbd11f67393d75c1ae35ea613632e1f939e4d93447f45beb880ba8ae2 |

The flat header layout serves the standalone Win32 module builds. `adapter_encode.hpp` contains upstream `adapter.cpp` with a header guard pragma and inline linkage for its three functions. Runtime entity collection, temporal tracking, visibility, attack classification, HUD sampling and seat encoding come from this snapshot.
