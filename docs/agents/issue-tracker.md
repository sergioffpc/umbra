# Issue tracker: GitHub

This repository's issues and specs are GitHub issues. Use the `gh` CLI for every operation.

## Conventions

- **Create an issue**: `gh issue create --title "..." --body "..."`. Use a heredoc for multi-line bodies.
- **Read an issue**: `gh issue view <number> --json number,title,body,labels,comments`.
- **List issues**: filter with `--label` and `--state` as needed:
  `gh issue list --state open --json number,title,body,labels,comments --jq '[.[] | {number, title, body, labels: [.labels[].name], comments: [.comments[].body]}]'`.
- **Make an issue a sub-issue of a parent**: `gh issue create --parent <parent> ...`. For an existing child, use `gh issue edit <parent> --add-sub-issue <child>` (`gh` 2.94+).
  - Older `gh`: `gh api --method POST repos/<owner>/<repo>/issues/<parent>/sub_issues -F sub_issue_id=<child-db-id>`. The id is the database id, as in **Blocking** below.
  - Without sub-issues, put `Part of #<parent>` at the top of the child body.
- **Comment on an issue**: `gh issue comment <number> --body "..."`
- **Apply / remove labels**: `gh issue edit <number> --add-label "..."` / `--remove-label "..."`
- **Close**: `gh issue close <number> --comment "..."`

Infer the repository from `git remote -v`. `gh` does this itself when it runs inside a clone.

## Pull requests as a triage surface

**PRs as a request surface: no.** _(`yes` means this repository treats external PRs as feature requests. `/triage` reads this flag.)_

With `yes`, PRs go through the same labels and states as issues, with the `gh pr` equivalents:

- **Read a PR**: `gh pr view <number> --comments` and `gh pr diff <number>` for the diff.
- **List external PRs for triage**: `gh api --paginate 'repos/{owner}/{repo}/pulls?state=open' --jq '.[] | select(.author_association | IN("OWNER","MEMBER","COLLABORATOR") | not) | {number, title, author: .user.login, author_association, labels: [.labels[].name]}'`.
- **Comment / label / close**: `gh pr comment`, `gh pr edit --add-label`/`--remove-label`, `gh pr close`.

Issues and PRs share one number space on GitHub, so a bare `#42` may be either. Try `gh pr view 42` first, then `gh issue view 42`.

## When a skill says "publish to the issue tracker"

Create a GitHub issue.

## When a skill says "fetch the relevant ticket"

Read it as in **Read an issue** above.

## Wayfinding operations

`/wayfinder` uses these operations. The **map** is a single issue, and its **child** issues are the tickets.

- **Map**: a single issue labelled `wayfinder:map`. Its body holds the Notes, Decisions-so-far and Fog. Create it with `gh issue create --label wayfinder:map`.
- **Child ticket**: an issue linked to the map as a GitHub sub-issue (see **Make an issue a sub-issue of a parent**).
  - Without sub-issues, add the child to a task list in the map body. Put `Part of #<map>` at the top of the child body.
  - Labels: `wayfinder:<type>`, where the type is `research`, `prototype`, `grilling` or `task`.
  - A claimed ticket is assigned to the developer who drives it.
- **Blocking**: GitHub's **native issue dependencies**, the canonical form that the UI shows.
  - Add an edge with `gh api --method POST repos/<owner>/<repo>/issues/<child>/dependencies/blocked_by -F issue_id=<blocker-db-id>`.
  - `<blocker-db-id>` is the blocker's numeric **database id**: `gh api repos/<owner>/<repo>/issues/<n> --jq .id`. It is _not_ the `#number` or the `node_id`.
  - GitHub reports `issue_dependencies_summary.blocked_by`. It counts the open blockers only, so it is the live gate.
  - Without dependencies, put a `Blocked by: #<n>, #<n>` line at the top of the child body.
  - A ticket is unblocked when every blocker is closed.
- **Frontier query**: finds the next ticket in three steps:
  1. List the map's open children: `gh issue list --state open`, limited to the map's sub-issues or task list.
  2. Drop each child with an assignee or an open blocker. An open blocker shows as `issue_dependencies_summary.blocked_by > 0`, or as an open issue in the `Blocked by` line.
  3. Take the first child left, in map order.
- **Claim**: `gh issue edit <n> --add-assignee @me`, the session's first write.
- **Resolve**: run `gh issue comment <n> --body "<answer>"`, then `gh issue close <n>`. Then append a context pointer, a gist and a link, to the map's Decisions-so-far.
- **Assets**: research findings and prototypes go in a comment on the ticket that produced them.
  - The comment is headed `## Findings` or `## Prototype`, and others link to it by its URL.
  - The comment is the record. It stands on its own, and never points into a branch for content.
  - A prototype that is code goes in fenced code blocks inside the comment.
  - An asset longer than one comment (65,536 characters) spans consecutive comments. Each comment links to the next.
- **Work branches**: research and prototypes may use a disposable `research/<name>` or `prototype/<name>` branch from `develop`. Commit and push to it freely. Such a branch never gets a PR and never merges into `develop`. Anyone may delete it at any time, since its outcome lives in the ticket comment.
- **Branches with a PR**: every branch that gets a PR uses a git flow prefix: `feature/`, `bugfix/`, `release/` or `hotfix/` (see `CONTRIBUTING.md`). Before you push a branch, check that `main` and `develop` exist on the remote. On an empty remote, the first branch pushed becomes the default branch.

## Issue lifecycle (mandatory for agents)

These rules bind every agent that works on an issue of this repository, with or without `/wayfinder`.

### Taking an issue

- **Assign before anything else.** The first write on an issue you take is `gh issue edit <n> --add-assignee @me`. The assignment shows that the issue is claimed. Never start work on an issue assigned to someone else.

### After the PR for an issue is merged

First check that the PR is merged: `gh pr view <pr> --json state,mergedAt`. Then:

1. **Close the issue.** PRs target `develop`, the repository's default branch under git flow. So `Closes #n` in the PR body closes the issue on merge. Check that the issue is closed. If it is open, close it: `gh issue close <n> --comment "Resolved by #<pr>"`.
2. **Unblock dependants.** List the issues that this issue blocks: `gh api repos/<owner>/<repo>/issues/<n>/dependencies/blocking`. For each one:
   - remove the edge: `gh api --method DELETE repos/<owner>/<repo>/issues/<dependant>/dependencies/blocked_by/<blocker-db-id>`. Without native dependencies, update the `Blocked by:` line instead;
   - comment `Unblocked by #<n> (merged in #<pr>)`.
3. **Remove the worktree**, if there is one: `git worktree remove <path>`, then `git worktree prune`.
4. **Delete the local branch** with `git branch -D <branch>`, once the merge is confirmed. A squash-merged branch is not an ancestor of `develop`, so `git branch -d` refuses it.
5. **Delete the remote branch**: `git push origin --delete <branch>`. Skip this step if GitHub has deleted the branch. Never delete `main` or `develop`.
