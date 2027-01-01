# Release Checklist (`indexrds`)

## 1. Code Freeze & Pre-Release Fixes
- [ ] Replace `<R_ext/Itermacros.h>` (`ITERATE_BY_REGION_PARTIAL`) in `src/R_indexrds.c` (`slice_altrep_sexp`) with direct `*_GET_REGION` calls to eliminate R 4.5+ non-API `REAL0` / `COMPLEX0` notes in `R CMD check`.
- [ ] Review open items in `TODO.md` and resolve anything release-blocking (e.g., doc audit fixes, `rdsi_return_t` error codes if targeting 0.1.0).
- [ ] Ensure `src/Makevars.in`, `src/Makevars.win`, `configure`, and `cleanup` are portable (no GNU make extensions, clean builds on macOS, Linux, and Windows).
- [ ] Clean up stray root scratch files (`default.profraw`, `prof_script_out.log`, `README.md~`, etc.) and verify `git status` is clean before tagging/profiling.

## 2. Final Lockstep Profiling & Committing Profiling Data
- [ ] Commit the release-candidate code changes first so the `# commit=<sha>` header in the TSVs matches the frozen code.
- [ ] Run the final lockstep scaling benchmark (with `caffeinate -i` on macOS to prevent idle-sleep spikes):
  ```bash
  caffeinate -i Rscript inst/bench/profile_scaling.R \
    bench_data inst/bench/results 3 0.01,0.25,0.50,1.00,2.00,5.00 raw,zran,bgzf,bzip2,blockxz
  ```
- [ ] (Optional, if included in `vignettes/performance.Rmd`) Run single-block `xz` for smaller scales (`0.01,0.25,0.50`) and `inst/bench/profile_codec_tuning.R` against the same frozen commit:
  ```bash
  caffeinate -i Rscript inst/bench/profile_scaling.R \
    bench_data inst/bench/results 3 0.01,0.25,0.50 xz
  ```
- [ ] Scan `inst/bench/results/timings.tsv` for anomalous per-rep outliers (e.g., sleep spikes) and verify all expected `(case, scale, format)` cells are present.
- [ ] Commit the canonical profiling output files to git (excluding `*.log`):
  - `inst/bench/results/fixtures.tsv`
  - `inst/bench/results/run_meta.tsv`
  - `inst/bench/results/timings.tsv`

## 3. Documentation & Vignettes
- [ ] Run `roxygen2::roxygenise()` and inspect generated `man/*.Rd` files (verify `@@@@` escapes and compact bracket expressions per `AGENTS.md`).
- [ ] Finish and knit `vignettes/performance.Rmd` against the committed `inst/bench/results/*.tsv` data; verify `vignettes/rdsipath.Rmd` builds cleanly.
- [ ] Resolve doc audit items from `TODO.md` (named atomic vectors note, `vignettes/rdsipath.Rmd` direct child existence examples, outdated `README.md` roadmap).
- [ ] Add/update `NEWS.md` summarizing changes for the release.

## 4. Packaging & `DESCRIPTION`
- [ ] Bump `Version:` in `DESCRIPTION` (e.g., `0.0.1` -> `0.1.0`).
- [ ] Add `URL` and `BugReports` fields (`https://github.com/gmbecker/indexrds`) to `DESCRIPTION`.
- [ ] Verify `Suggests` in `DESCRIPTION` includes every package used in vignettes/tests (e.g., `rtables` if used in `vignettes/performance.Rmd`).
- [ ] Verify `.Rbuildignore` excludes dev/scratch/benchmark-log files (`RELEASE_CHECKLIST.md`, `inst/bench/results/*.log`, `bench_data/`, `src/src_tests/`, etc.) and that `R CMD build .` produces a clean, reasonably sized tarball.

## 5. Testing & `R CMD check`
- [ ] Run full C & CLI test suite (with UBSan): `bash src/src_tests/run_tests.sh`.
- [ ] Run full R `tinytest` suite: `Rscript tests/tinytest.R`.
- [ ] Run C coverage check (`inst/tools/c_cov_from_r.sh`) and confirm no unexpected uncovered paths.
- [ ] Run `R CMD build . && R CMD check --as-cran indexrds_<version>.tar.gz` with 0 errors, 0 warnings, 0 notes (and 0 compiler warnings).
- [ ] Verify cross-platform checks (Linux, Windows via win-builder / GitHub Actions, macOS).

## 6. Tag & Release
- [ ] Create annotated git tag (`git tag -a v<version> -m "indexrds <version>"`) and push branch + tag to GitHub.
- [ ] Publish GitHub release (and submit to CRAN if targeting CRAN).
