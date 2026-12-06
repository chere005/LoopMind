# demucs.cpp in LoopMind

Source: https://github.com/sevagh/demucs.cpp at commit 4edae497a114de1ccb17ac9b4a2b8fc0144714d7
(`src/` and `LICENSE` only; MIT). Eigen comes from FetchContent at the commit demucs.cpp pins
(dd8c71e62852b2fe429edb6682ac91fd1c578a26, MPL-2.0).

LoopMind changes:
- `src/layers.cpp` `group_norm`: the same maths (per frequency and group mean, N-1 variance), walked
  in memory order instead of a strided slice copy per group. About twice as fast on Apple Silicon;
  the stems are unchanged.

The model weights are not in the repository: `ggml-model-htdemucs-4s-f16.bin` (htdemucs, MIT,
converted for demucs.cpp) is downloaded on first use and checked against its SHA-256.
