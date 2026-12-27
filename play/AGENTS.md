# Gangho Headless

- This is a standalone Mudlet project. Do not change or reuse another client's live sessions, configuration, credentials, maps or automation.
- Inspect received lines and confirm game rules with the player before automating. Use Mudlet's profile pool and Lua triggers, aliases, timers and events. Put game-specific work in `play/lua/`, not in the engine.
- Do not import the GHMUD map or depend on TinTin's or Mudlet's mapper. Space learning starts with observed movement during play; see [SPACE-LEARNING.md](SPACE-LEARNING.md). Do not implement a speculative algorithm before there is play evidence.
- Run loopback tests by default. Do not connect to the game or send game commands on the player's behalf unless explicitly requested.
- See [README.md](README.md) for play, live reload, the build and CodeGraph. Keep local state under the ignored `.local/` directory.
