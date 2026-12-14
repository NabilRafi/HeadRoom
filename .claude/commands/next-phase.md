---
description: Start the next unfinished phase of docs/PLAN.md
---
Read CLAUDE.md, docs/PROGRESS.md and docs/PLAN.md. Find the first phase whose acceptance criteria are
not all ticked. Plan it as a short task list, show me the list, then implement it task by task with
tests, running `make && make test` after each task. When all acceptance criteria pass, tick them in
PLAN.md, append a dated entry to docs/PROGRESS.md (done, stubs, numbers with CSV paths, problems and
fixes, next step) and commit as `phase-N: <summary>`. If a step needs root or a desktop session you
cannot reach, give me the exact commands and the output you need back.
