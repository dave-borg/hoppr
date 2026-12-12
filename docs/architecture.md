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

  **Staying current.** GitHub can't call a laptop (a webhook needs a public address), so Hoppr
  asks, every minute, focused or not. Each repo gets one conditional request for its most
  recently updated issue, sent with the etag of the last answer. When nothing changed GitHub
  answers 304, which is free: it doesn't count against the API limit. A repo that did change
  is read incrementally: only the issues updated since the newest update already seen (by
  GitHub's clock), usually one. A deleted or transferred issue never shows as updated, so a
  repo is read in full at start, on `R`, and when it changes more than an hour after its last
  full read. An event from a runner triggers the same check at once. A closed issue still wearing a `hoppr:` column label (a PR merged from
  In Review) has the label taken off.
- **`src/remote.*`**: runs scripts on a machine over ssh, sharing one connection per machine;
  answers ssh's passphrase prompt from the keyring (`src/keyring.*`).
- **`src/runners.*`**: the machines, and the check that says whether each can run tickets.
  See [runners.md](runners.md).
- **`src/Main.qml` and friends**: layout and keys only.

## Asking about a column

Each column's **Ask** button opens Claude on the project's machine about the tickets that
column shows, in the board's order and with its filters: for questions like "what should I do
first?". Hoppr fetches each of their repos (cloning any it lacks), fast-forwards the clean
checkout on the default branch, and starts Claude in `$ws/repos` with a prompt listing the
tickets: labels, Claude's open question or last step, the pull request, and the description,
each cut to a share of a fixed budget so a long backlog stays a sensible size. Claude can
comment, relabel or rewrite tickets when you agree, keeping the state block, and leaves the
`hoppr:` column labels alone unless asked.

## Dispatching

`src/dispatcher.*` runs each project's queue. **Run queue** (`Space`) turns it on for the
project; it stays on until you pause it, across restarts. Whenever GitHub has been read, or the
queue changes here, it looks at each running project:

1. It asks the project's machine which tmux sessions are alive (`tmux ls`). A queued ticket
   with a live session is running: nothing to do. This is asked every time rather than
   remembered, so a session that died, or one started from another laptop, shows as it is.
2. Otherwise it takes the top ticket in In Progress and **claims** it: the machine, branch and
   Claude session id go into the issue's state block, and any answer waiting there is used up.
3. Over ssh it runs the start script: installs `hoppr-ticket` and `hoppr-run` into the
   workspace's `bin`, clones the repo or fetches it, makes the ticket's worktree on its branch
   (from the pushed branch when one exists, otherwise from the default branch), writes the
   prompt to a file, and starts `hoppr-run` in a tmux session named for the ticket. A session
   with that name already alive means someone else started it, so it's left alone.
4. `hoppr-run` runs `claude -p` with the prompt, its own session id, and no permission prompts,
   since nobody is watching. Its output is kept in `logs/` and shown, readably, in the tmux
   session.

Claude reports with **`hoppr-ticket`** (`src/runner/hoppr-ticket`, Python 3.9):

| Command | Does |
| --- | --- |
| `hoppr-ticket progress "step" [--checks 3/5]` | Commits and pushes, sets the step on the issue |
| `hoppr-ticket block "question"` | Commits and pushes, moves the issue to Blocked with the question, and comments it on the issue |
| `hoppr-ticket review [pr url]` | Commits and pushes, moves the issue to In Review with its pull request |

Each one ends with a line in the workspace's `events.log`. The app follows that file over one
ssh connection per machine (`tail -F`), so when a ticket blocks or goes to review it reads
GitHub at once and starts the next. When Claude exits, `hoppr-run` runs `hoppr-ticket
finished`: a ticket still In Progress then goes to Blocked with "Claude stopped without
finishing", so a ticket never claims to run when nothing is.

The queue stops only when it's empty or everything left is Blocked. If a ticket can't even
start (a clone fails, gh isn't signed in), the ticket goes to Blocked with the reason and the
queue pauses, since the next ticket would most likely fail the same way.

**Answering** a Blocked ticket (click it) posts the answer as a comment, stores it in the
state block, and puts the ticket at the top of the queue. When it runs, Claude resumes the
same session (`claude --resume`) with the answer as its next message, so it keeps everything
it knew. Moving a Blocked ticket back to In Progress by hand does the same without an answer:
Claude is told to read the issue's comments.

**Activity.** Clicking a ticket that has run shows what Claude has done on it, live while it
runs: what it says, each tool it uses and what for, its progress reports, failures, and how
each run ended. It is the run's log on the machine (`logs/<project>/<tag>-<number>.jsonl`, every
run of the ticket in one file), followed over ssh while the ticket is on screen and turned into
lines a person reads.

**Sessions.** Clicking a ticket also offers its Claude session, in your terminal over ssh:

- **Open in terminal** for the running ticket: attaches to its tmux session.
- **Open Claude session** for a ticket that has run: `claude --resume` in its worktree, to
  talk it through or take over.
- **Ask Claude about it** for any other ticket: a new Claude in Hoppr's clone of the repo,
  with the ticket, to refine it. It edits the ticket with `gh`, and commits nothing.

**Stop** kills the running ticket's session and puts it in Blocked.

### Two things to know

- **Claude runs without permission prompts** (`--dangerously-skip-permissions`) on the runner
  machine. That is what lets it work unwatched; it's why each ticket has its own worktree and
  branch, and why the machines should be ones you're happy for Claude to drive.
- **The queue moves on only while Hoppr is open.** A running ticket carries on and reports to
  GitHub with Hoppr closed, but the next one starts when Hoppr next sees the queue.
