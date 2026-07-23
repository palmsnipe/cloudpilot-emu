# Palm development fork

This fork carries Palm device, automation, networking, and input work that is not yet part of
upstream CloudPilotEmu. The changes are maintained as Git commits so they can be updated and
submitted upstream independently.

## Branches

- `master` mirrors `cloudpilot-emu/cloudpilot-emu:master` and does not contain fork changes.
- `palm-dev` is the tested integration branch containing all fork changes.
- `archive/2.1.8-palm-dev` preserves the original Palm development working tree based on the
  `2.1.8` tag. Treat this branch as immutable.
- `feature/*` branches are short-lived branches for focused upstream pull requests.

The `origin` remote is this fork. The `upstream` remote is the official CloudPilotEmu repository.

## Updating from upstream

First update the clean mirror branch:

```sh
git fetch upstream
git switch master
git merge --ff-only upstream/master
git push origin master
```

Then replay the integration commits on the updated upstream branch in a temporary update branch:

```sh
git switch palm-dev
git switch -c update/upstream-YYYY-MM-DD
git rebase upstream/master
```

Build and test the result before updating `palm-dev`. Do not rewrite the archive branch.

## Preparing an upstream pull request

Create each pull request from the current upstream branch and cherry-pick only the commits needed
for one feature:

```sh
git fetch upstream
git switch -c feature/short-description upstream/master
git cherry-pick <commit> [<commit> ...]
```

Resolve dependencies explicitly. For example, Zire 72 camera, SD, and audio work depends on the
base Zire 72 support and may need stacked branches until the base support is accepted upstream.

After cleaning up and testing the feature branch, push it to the fork and open a pull request
against `cloudpilot-emu/cloudpilot-emu:master`.

Patch files are exports, not the source of truth. Generate them from reviewed commits when needed:

```sh
git format-patch upstream/master..feature/short-description
```

The proposed pull-request order and the preparation checklist for the first contribution are in
[`UPSTREAM_PULL_REQUESTS.md`](UPSTREAM_PULL_REQUESTS.md).

## Licensing

CloudPilotEmu and the modifications in this fork are distributed under the repository's existing
GNU General Public License version 3.
