# Hoppr

A Kanban board for GitHub issues that feeds tickets to Claude Code one at a time.

![The Flow board for a project with six repos](docs/screenshot.png)

You write and review tickets. Hoppr runs them. Each project gets its own board, which pulls
issues from several GitHub repos. Put tickets in **In Progress** and Hoppr hands the top one to
Claude Code on a runner machine (a Mac Mini on your network, over SSH). If Claude needs an answer
from you, the ticket moves to **Blocked** and the next one starts. Once you answer, it goes back
to the top of the queue.

> Status: early. The boards work against GitHub today: projects across several repos, the Flow
> board, the Plan board, and drag and drop that writes to the issues. The runner that hands
> tickets to Claude Code is next. See [docs/architecture.md](docs/architecture.md).

## Columns

| Column | Who moves tickets here | Meaning |
| --- | --- | --- |
| Backlog | you | Ideas and rough tickets |
| Ready | you | Specced, with acceptance checks |
| In Progress | you | A queue: the top ticket runs |
| Blocked | Claude | Claude asked you a question |
| In Review | Claude | Pushed, reviewed, CI green |
| Done Done | you, by merging | Merged |

## Principles

- **One ticket at a time** per project. The runner stops only when the queue is empty or every
  ticket left is Blocked.
- **Everything on a branch.** One branch per ticket, committed and pushed at every step.
- **State lives on GitHub.** Column, queue order, branch and session are stored on the issue as
  labels and a hidden block at the end of the issue body, and Claude writes them itself. Reinstall Hoppr, add the repos
  again, and every ticket comes back where it was. Only machines and project lists are kept by
  the app.
- **Labels are the plan.** A second view lays out tickets by GitHub labels you choose
  (`v1`, `v2`, `launch`…), so you plan by dragging, not by naming conventions.
- **Talk a column through.** Every column has an **Ask** button that opens Claude with the
  tickets it shows, for questions like "what should I do first?".

## Shortcuts

| Key | Action |
| --- | --- |
| 1–9 | Switch project |
| P | Switch between Flow and Plan |
| N | New project |
| S | Project settings: repos, tags, name, the machine it runs on |
| M | Runner machines |
| Space | Run or pause the project's queue |
| L | Add a label column to the plan |
| R | Read GitHub again |
| ? | Show the shortcuts |
| Q | Quit |

Hoppr talks to GitHub through the [GitHub CLI](https://cli.github.com), so install it and run
`gh auth login` first.

Press **Run queue** (`Space`) and Hoppr works through In Progress from the top, one ticket at a
time, on the project's machine. Click a ticket to answer Claude's question, follow what Claude is
doing as it works, or open a Claude session about it. How it works: [docs/architecture.md](docs/architecture.md#dispatching).

Tickets run on machines you reach over ssh, such as a Mac mini. Add them with `M`; Hoppr checks
each for git, gh, Claude Code and tmux, and gives the command to fix anything missing. Key
passphrases go to your keyring, never to Hoppr's files. See [docs/runners.md](docs/runners.md).

## Building

Hoppr is a Qt Quick app for [Omarchy](https://omarchy.org).

```sh
bin/build   # cmake into build/
bin/test    # build, then run the tests offscreen
cmake --install build --prefix ~/.local   # add it to the app launcher
```

## License

Copyright (C) 2026 Dave Borgeest

Hoppr is free software: you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation, either version 3 of the
License, or (at your option) any later version. See [LICENSE](LICENSE).

Anyone may use, change and share Hoppr, but every copy and every changed version must stay
under the GPL, with its source code available. It can't be taken into closed, proprietary
software.
