---
description: Audit the daemon's safety rules
---
Audit daemon/ against the "Hard rules" in CLAUDE.md: originals saved before every change, full restore
on exit/signals/disable, deny list and kthread/PID1/self filtering, no RT policies anywhere, every
syscall return checked, signal handlers async-signal-safe, dry-run calls no setters. Report each rule
as PASS/FAIL with file:line evidence, then fix every FAIL and run scripts/verify_restore.sh.
