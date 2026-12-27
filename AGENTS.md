# armv7

Follow doc/core-contract.md, shared unchanged with the other cores. Keep the
core self-contained. Only the consumer knows the device, firmware, I/O,
schedule and clock. Generate LLVM 19 ahead of execution. No interpreter,
runtime compilation, firmware specializations or alternative emitters.

Use C++23, Clang 19, Ninja, warnings as errors, clang-format, clang-tidy,
GPL-3.0-only and SPDX. Keep experiments and manuals ignored in build/local
or doc/local. Test only through the public interface with authored programs.
Keep coverage, open questions and benchmarks reproducible. Report source and
test line deltas with each publication. No GitHub workflows.

Speak German with the user. Use English in the repository and on GitHub.
One active issue and hostname/issueid_slug work branch per host and agent.
Verify branch and index, review and test before explicit work-branch push.
Link the issue in a pull request to main. Respect protection, merge, update
the issue and remove merged branches. Never push directly to main.
