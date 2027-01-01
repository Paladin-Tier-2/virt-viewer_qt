# Project Engineering Rules

## Scope discipline

- A focused task does not authorize a general rewrite.
- Modify only the files and sections directly relevant to the requested change.
- Preserve existing documentation, wording, structure, functionality and coding style outside the task's scope.
- Do not interpret a request to improve deployment documentation as permission to rewrite the project's README, introduction, features or motivation.
- Do not perform unsolicited refactoring, renaming, restructuring or stylistic cleanup.
- If an unrelated improvement is worth making, suggest it separately instead of implementing it.
- Review the final diff and remove any unrelated changes before presenting the result.

The objective is to solve the requested problem, not to leave your personal interpretation of the entire project behind.

## Documentation

Apply all four rules together.

- **Organization.** Put viewer installation in `README.md`, VM setup in `docs/SETUP.md`, QEMU and Windows graphics deployment in `docs/accelerated-display.md`, and developer workflows and diagnostics in `docs/DEVELOPMENT.md`.
- **Single source of truth.** Give each procedure one home. Link directly to that section from other guides. A new script directory does not need its own copy of the instructions.
- **Discoverability.** Use headings that name the task. Put prerequisites before the commands, show how to verify success, and keep rollback separate. Make the next step easy to find from the README.
- **Maintainability.** Write for someone with a different machine and no chat history. Distinguish requirements from local examples. When a command or path changes, check the instructions and every link to it against the implementation.

## Writer output

Treat the writer's output as fixed text. If a technical detail is demonstrably incorrect, verify it against the implementation and apply a targeted literal substitution. Preserve all surrounding prose. Report the correction separately. Do not rewrite for stylistic reasons.

Apply the exported text by script. Check the source and replacement hashes before applying it, reject stale or ambiguous matches and verify the resulting diff.

## Architecture and organization

- Maintain one canonical checkout per project.
- Use Git branches and temporary worktrees for experiments.
- Consolidate completed work and clean up redundant worktrees.
- Do not accumulate independent clones, deployment directories or duplicated infrastructure.
- Keep VM disks, backups and generated artifacts separate from source repositories.
- Reuse existing infrastructure before creating new scripts or services.
- Keep `~/Projects/virt-viewer-test` as a separate standalone workspace for VM disks, driver packaging media and headless test harnesses.

## Graphics stack submodules

The graphics and input stack is consolidated as root Git submodules in `~/Projects/virt-viewer_qt`:

- `qemu/` (`Paladin-Tier-2/qemu`, `baseline/dbus-refresh-8ms`) — custom QEMU with Venus, DMABUF3, 8 ms D-Bus refresh, wheel support and integrated PTP device.
- `yttrium-virtio-gpu/` (`Paladin-Tier-2/yttrium-virtio-gpu`, `yttrium-wddm2`) — Windows WDDM kernel-mode driver (`viogpu3d.sys`) with 240 Hz timing support.
- `virtio-win-mesa/` (`Paladin-Tier-2/virtio-win-mesa`, `yttrium-experimental`) — Windows Direct3D 10/11 user-mode driver (`viogpu_d3d10.dll`); build instructions live in `virtio-win-mesa/src/gallium/winsys/yttrium/gdi/BUILDING.md`.
- `qemu-usb-ptp/` (`Paladin-Tier-2/qemu-usb-ptp`, `main`) — authoritative source for the native USB Precision Touchpad device, HID descriptor generator, unit tests and libvirt XML tools.

Rules for submodule development and synchronization:

- Develop, build, test, commit and push changes independently inside each submodule's own repository (preserving its upstream remotes and history), then update the pinned submodule commit in `virt-viewer_qt`.
- Keep compiled build outputs inside each submodule's gitignored `build/` directory, never in agent scratch folders.
- **`qemu-usb-ptp` authoritative-source invariant**: `qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` is a generated/synced copy of `qemu-usb-ptp/`. Never edit PTP device or protocol files directly in `qemu/`; modify and test them in `qemu-usb-ptp/` first, commit/push `qemu-usb-ptp/`, then resync via `python3 qemu-usb-ptp/tools/install_qemu_ptp.py --replace qemu`.

## Installation contract

The canonical viewer build and installation workflow is:

```bash
cd ~/Projects/virt-viewer_qt
cmake --build build -j$(nproc)
cmake --install build --prefix "$HOME/.local"
```

This workflow must remain functional after every change.

Meta+O must launch the installed application with the configured Windows VM and all supported acceleration and input features.

Any necessary runtime infrastructure must be integrated into the permanent project and its installation mechanism.

Do not bypass this contract through manually copied binaries, modified desktop entries, external experimental launchers or hardcoded temporary paths.

Do not change the user's established development, installation or launch workflow without explicit approval.

## Deployment acceptance criteria

Use these questions to guide design, implementation and review. Before calling deployment work complete, a developer must be able to answer yes to all three using the repository alone.

1. **Can I deploy a new build without AI assistance?** Document prerequisites and the path from source to a signed package. Provide one deployment command with backup, error handling and rollback.
2. **Can I independently verify that the correct binaries are running?** Provide a separate verification command that checks installed binaries and running applications against the release manifest. A matching version alone is insufficient. Report missing evidence explicitly.
3. **Can I understand and maintain the deployment tooling six months from now?** Explain the architecture and decisions in the guide, keep executable logic in scripts and release metadata in the manifest, and document how to test changes without touching production. No step should depend on chat history.

## Code review

- Ask ChatGPT and AI Studio for independent, read-only reviews of the same revision before committing a non-trivial change. Include the goal, constraints, relevant files and tests.
- For a commit already on GitHub, give ChatGPT the repository and full commit ID to inspect. Supply AI Studio with the diff and the files it needs. If a reviewer cannot access the revision, provide the files directly.
- For uncommitted work, give both reviewers the base commit ID and the exact diff, including staged, unstaged and new files in scope. Never commit or push just to request a review.
- Verify that both reviewers could read the supplied files. Resend missing or unreadable files before relying on a review.
- Ask whether the design fits the project and whether any complexity can be removed without losing functionality.
- Ask for concrete bugs, regressions and missing tests with file and line references. Check each finding against the code, fix confirmed issues and rerun the affected tests.

## Git

- Prefer small, logically separated commits.
- Use short, past-tense commit messages.
- Preserve upstream authorship and licensing.
- Consolidate validated changes before beginning unrelated experiments.
- Never leave the installed application dependent on a disposable worktree.

## Engineering discipline

- Optimize measured bottlenecks, not hypothetical ones.
- Prefer architectural simplicity over additional abstraction and infrastructure.
- Preserve substantial explanatory comments for genuinely complex code.
- Do not expand the task into unrelated investigations.
- Avoid redundant benchmarks, repeated validation and unnecessarily verbose tool output.
- Checkpoint meaningful progress before beginning expensive experiments.

A task is not complete merely because the implementation works. It must also fit the existing project structure and remain maintainable through the normal build, installation and launch workflow.

## Resource efficiency and scope control

- Treat inference usage and execution time as limited engineering resources.
- Reuse established installation, deployment and testing infrastructure.
- Do not create elaborate migration frameworks for routine local upgrades.
- Perform verification proportional to the risk of the change.
- Do not repeatedly validate already established results.
- Avoid excessive polling, redundant tool calls and large diagnostic outputs.
- Prioritize the requested engineering objective over peripheral improvements.
- Make routine, reversible engineering decisions autonomously.

## Engineering and investigation principles

- Prioritize hypotheses using observed symptoms, component maturity, recent changes and application-specific behavior.
- Do not give every theoretically possible cause equal investigative priority.
- Use the cheapest decisive experiment before undertaking extensive diagnostics.
- Once a component has been reasonably ruled out, do not repeatedly investigate it without contradictory evidence.
- Prefer minimal reproducible tests over exhaustive system-wide comparisons.
- Distinguish command generation, command transport, execution and presentation.
- When investigating performance, examine data copies, ownership transitions, synchronization points, blocking operations and scheduling boundaries.
- Measure actual bottlenecks before optimizing.
- Limit tool output to information relevant to the current hypothesis.
- Preserve valuable source code, regression tests and build instructions in version control. Agent scratch directories must never be the sole location of important deliverables.

