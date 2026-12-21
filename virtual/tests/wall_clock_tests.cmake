# Included by ctest after the virtual board's discovered tests (virtual/tests/CMakeLists.txt): the
# tests that count on the wall clock (the board's real time, sv_realtime_start, against
# std::chrono) run alone. Under a busy ctest -j the others starved them: the board then rendered
# 0.4 s of audio in their 5 s (GitHub's host job, 2026-12-21).
set_tests_properties(
  "virtual.api: real time: the board runs by itself, its audio comes through the FIFO"
  "virtual.api: real time started and stopped from many threads at once: one thread runs it, and it stops"
  "virtual.api: sv_audio_source plays what the board's thread rendered ahead: the output paces the board, the wall clock without one"
  "virtual.module slots: a package installs at 48 KB/s of board time or more besides its erase, within 4 s of the PC's"
  PROPERTIES RUN_SERIAL TRUE)
