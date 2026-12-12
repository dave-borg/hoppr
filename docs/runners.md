# Runner machines

A runner is a machine Hoppr reaches over ssh, where Claude Code works on tickets. Machines are
app-wide: you set each one up once (`M`), and each project picks the machine its tickets run on
(`S`, "Runs on"). A machine runs one ticket per project at a time, so three projects can share
one Mac mini, or each have their own.

## Signing in

Hoppr never uploads, copies or stores a private key. Two choices:

- **A key file.** Pick one of your keys in `~/.ssh`. If it has a passphrase, type it once: it
  goes to your desktop keyring (GNOME Keyring, through `secret-tool`), never to Hoppr's config.
  When ssh needs it, ssh asks Hoppr itself (as its `SSH_ASKPASS` helper), and Hoppr answers
  from the keyring. It answers a key's passphrase and nothing else: a question about trusting a
  new host, or a password prompt, is refused, so ssh fails rather than accepting something
  nobody saw.
- **Your ssh agent and `~/.ssh/config`.** For a host alias, a jump host, or keys an agent
  already holds. Hoppr runs ssh in batch mode, so it never waits on a prompt.

All commands to a machine share one connection (`ControlMaster`, kept ten minutes after the
last command), so a key is unlocked once rather than for every command.

The first connection to a new machine needs its fingerprint confirmed. Use **Terminal** on the
machine's card once and answer yes; Hoppr won't answer that for you.

## The workspace

Each machine has a workspace folder, `~/dev/hoppr` unless you change it. It is not in `/tmp`:
macOS clears `/tmp`, and with it any unpushed work and Claude's session. Hoppr refuses a
workspace there.

```text
~/dev/hoppr/
  repos/<owner>/<name>/                 Hoppr's own clone of each repo, never yours
  work/<project>/<tag>-<number>/        one git worktree per ticket
```

There are no collisions because nothing is shared that two tickets could both change:

- **Your own checkouts are never touched.** Hoppr clones each repo into its own folder, even on
  a machine where you also work by hand in `~/dev`.
- **One worktree per ticket**, on its own branch `hoppr/<tag>-<number>-<slug>`. Worktrees share
  the clone's objects, so a new ticket costs seconds, not a full clone, and two tickets in the
  same repo never share a working folder.
- **One tmux session per ticket**, named `hoppr-<project>-<tag>-<number>`.
- **A live session is the lock.** Before starting a ticket, Hoppr writes the machine and the
  session into the ticket's state, then starts its tmux session only if no session of that
  name is alive. A second copy of Hoppr (another laptop) asks the machine, sees it running, and
  leaves it alone.

Worktrees stay after a ticket is done, for now: clearing away merged tickets' worktrees is still
to come.

## Checks

Opening the Machines screen, saving a machine, or pressing **Check** runs one short script on
the machine. It looks for everything a ticket needs:

| Check | Why |
| --- | --- |
| git, and a commit name and email | Every step is committed |
| GitHub CLI, signed in with access to repos | Claude updates the ticket and opens the pull request |
| git through gh (`gh auth setup-git`) | So `git push` uses the same login |
| Claude Code, signed in | It does the work |
| tmux | Sessions outlive the ssh connection, so you can open them later |
| Workspace writable, disk space | Clones and worktrees |
| Python 3 | Claude reports on the ticket with `hoppr-ticket`, a Python script |
| Homebrew (Mac) | The fixes below use it |

A Mac's ssh shell leaves Homebrew off the PATH, so every script Hoppr runs puts
`~/.local/bin`, `/opt/homebrew/bin` and `/usr/local/bin` first, plus any extra folders you add.

Each problem comes with the command that fixes it, and **Run in terminal** opens your terminal
on the machine with that command typed in, so you see it run and answer its questions (a
browser sign-in, a sudo password). Hoppr doesn't install anything by itself.

## Keeping the ticket in sync

This laptop and the runner both write to the same issue: you move tickets, and Claude reports
its progress. Nothing is lost because:

- **Each field has one owner.** The queue order (`rank`) is the app's. The branch, session,
  step, checks, question and claim are the runner's. The column labels are added and removed
  one at a time, which GitHub applies as given, not as a whole set.
- **The body is read just before it is written.** When the app changes the state block, it
  reads the issue fresh, changes only its own fields, and writes straight after, with nothing
  of its own in between. The rest of the body, including anything you or Claude wrote a second
  ago, stays as it was.
- **Your answers to Claude go as issue comments,** which never overwrite anything.
- **The runner pushes before it reports.** A ticket only says In Review once its branch is on
  GitHub.
