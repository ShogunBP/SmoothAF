# SmoothAF Roadmap

These are planned next steps and open engineering goals, not yet completed features.

- **Multi-Lens Calibration:** Benchmark `lens_focus()` step durations, reversal symmetry, and settle latency on additional Canon EF / EF-S lenses beyond the EF 50mm f/1.8 STM.
- **Additional Camera Ports:** Validate additional Magic Lantern Legacy targets beyond EOS 600D / 1.0.2 when matching symbol tables and physical hardware are available.
- **Low-Light & Side-Profile Robustness:** Improve target retention in dim lighting and shallow-DoF side profiles (such as f/1.8 with high-contrast background edges) without increasing hunting.
- **Faster Safe Refocusing:** Evaluate real-world `Episode Cooldown` (`500 ms` / `300 ms`) and `Post-Move Settle` tuning per preset once EF 50mm STM physical logs confirm low hunting rates.
- **Automated Release Packaging:** Continue refining reproducible Docker host + ARM builds, HTML menu/timing generators, and clean `v2.0` release promotion.

Continuous AF and H.264 Movie tracking remain bounded experimental paths under strict safety gates (`Enable`, cooperative `STOP`, single-task ownership, and RAW/custom recording exclusions).
