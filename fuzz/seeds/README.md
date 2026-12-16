# Fuzz seed fixtures

Small valid inputs copied into `build/fuzz/corpus` by `scripts/fuzz.py` and
replayed by `src/tests/fuzz_seed_tests.cpp` through the production decode and
listing paths. Keep these deterministic, tiny, and focused on one format
feature or metadata variant per file.
