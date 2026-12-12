# Hoppr

A Kanban board for GitHub issues that feeds tickets to Claude Code one at a time.

You write and review tickets. Hoppr runs them. Each project gets its own board, which pulls
issues from several GitHub repos. Put tickets in **In Progress** and Hoppr hands the top one to
Claude Code on a runner machine (a Mac Mini on your network, over SSH). If Claude needs an answer
from you, the ticket moves to **Blocked** and the next one starts. Once you answer, it goes back
to the top of the queue.

> Status: early. The mockups are done and the app is being built.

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
  labels and one hidden comment, and Claude writes them itself. Reinstall Hoppr, add the repos
  again, and every ticket comes back where it was. Only machines and project lists are kept by
  the app.
- **Labels are the plan.** A second view lays out tickets by GitHub labels you choose
  (`v1`, `v2`, `launch`…), so you plan by dragging, not by naming conventions.

## Building

Hoppr is a Qt Quick app for [Omarchy](https://omarchy.org).

```sh
bin/build   # cmake into build/
bin/test    # build, then run the tests offscreen
cmake --install build --prefix ~/.local   # add it to the app launcher
```

## License

MIT
