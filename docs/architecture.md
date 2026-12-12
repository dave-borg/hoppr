# Hoppr architecture

Hoppr is a desktop app (this repo) plus a few shell tools it installs on each runner machine.
GitHub is the source of truth for every ticket. The app keeps only its own setup.

## Where things live

| What | Where | Survives a reinstall? |
| --- | --- | --- |
| Projects, their repos, label sets, machines | `~/.config/hoppr/config.json` | No: you add them again |
| Ticket column | A label on the issue: `hoppr:ready`, `hoppr:in-progress`, `hoppr:blocked`, `hoppr:in-review`. No label means Backlog. A closed issue is Done Done. | Yes |
| Queue order, branch, session, runner, progress, open question | A hidden block at the end of the issue body: `<!-- hoppr:state {json} -->` | Yes |
| Plan (v1, v2, launch…) | Ordinary GitHub labels, chosen per project as a label set | Yes (the label set itself is app setup) |
| Claude's conversation | A tmux session on the runner, and Claude Code's own session files there | While the runner keeps them |

The state block sits in the body, not a comment, so one `gh issue list` call reads every
ticket's full state.

## Pieces

- **`src/ticketstate.*`**: pure functions. Column from labels, reading and writing the state
  block, queue ranks. Fully unit tested.
- **`src/config.*`**: loads and saves the app's setup, atomically.
- **`src/github.*`**: talks to GitHub through the `gh` CLI, asynchronously. Using `gh` means
  Hoppr never handles a token. Tests swap in a fake `gh` script.
- **`src/backend.*`**: the board. Tickets for the current project, grouped by column (Flow) or
  by label (Plan), filtered by repo and label. Moves are shown at once and written to GitHub
  behind the scenes; if GitHub refuses, the board reloads and says why.
- **`src/remote.*`**: runs scripts on a machine over ssh, sharing one connection per machine;
  answers ssh's passphrase prompt from the keyring (`src/keyring.*`).
- **`src/runners.*`**: the machines, and the check that says whether each can run tickets.
  See [runners.md](runners.md).
- **`src/Main.qml` and friends**: layout and keys only.

## Dispatching (next milestone)

The app dispatches. For each project with a queue, it:

1. Takes the top ticket in In Progress.
2. Claims it, then over ssh starts `claude` in a tmux session on the project's machine, in the
   ticket's own worktree on its own branch, with the ticket and the project's rules as context.
3. Claude updates the ticket itself with `hoppr-ticket`, a small script Hoppr installs on the
   runner: `hoppr-ticket progress`, `hoppr-ticket block "question"`,
   `hoppr-ticket review <pr>`. Each call commits and pushes first, then edits the issue with
   `gh`, then writes a line to `~/hoppr/events.log`.
4. The app follows that log over one long-lived `ssh … tail -F`, so it reacts the moment a
   ticket blocks or finishes rather than polling.
5. If Claude stops without calling `block` or `review`, the app marks the ticket Blocked with
   "Claude stopped without finishing". The ticket's state is never left stale.

Unblocking writes your answer to the issue, puts the ticket at the top of the queue, and when
its turn comes types the answer into the same tmux session, so Claude keeps its context. If
that session is gone, `claude --resume` picks it up from the session id in the state block.

Opening a session runs your terminal with `ssh -t <machine> tmux attach -t hoppr-<tag>-<n>`.
An Ask session for a Backlog or Ready ticket starts a fresh `claude` in a read-only checkout,
with the ticket as context and permission to edit only the issue.
