# Test fixtures

`proc/` is a small copy of a real `/proc`, captured on 2026-12-16 in the project's VM (Ubuntu 24.04,
kernel 7.0.0-44, x86_64). It holds only what the parsers and the sampler read:

| PID | What it is | Why it is here |
|---|---|---|
| 1 | `systemd` | an ordinary process |
| 2 | `kthreadd` | a kernel thread |
| 12 | `kworker/u16:0-events_power_efficient` | a kernel thread whose name is longer than 15 characters |
| 2384 | `(my) proc` | a name with spaces and parentheses |
| 2385 | `spin4` | the main thread sleeps while 4 other threads spin (frozen with SIGSTOP, so all its files belong to the same moment) |
