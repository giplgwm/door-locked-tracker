# Project rules

- **Commit work as we go - Every commit must include an update to [DESIGN.md](DESIGN.md).** Update the section(s) the change affects, and add a dated entry to the decision log at the bottom saying what changed and why. DESIGN.md is the project's long-term memory of why things are the way they are, so read it before changing a design decision.
- Never commit `firmware/include/secrets.h` (Wi-Fi credentials). It is git-ignored.
- PlatformIO lives in `~/.platformio/penv`. Build with `~/.platformio/penv/Scripts/pio.exe run` from `firmware/`.
- Always use Context7 to verify API documentation, library versions, dependencies, and implementation details before generating code that relies on external frameworks or libraries.