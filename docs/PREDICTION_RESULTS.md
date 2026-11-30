# Synthetic prediction results

The finale solver returned 928 correct predictions and zero wrong predictions across 14 software-generated conditions. It abstained 4,952 times. Another 196 encoder/target cases had no source data. All 149 negative controls abstained. These measurements describe this corpus and these seeds. Real-remote testing remains **NOT DONE**.

The source generator attempted 62 encoder names. Sixty produced timing rows. IRHitachiAc3 reported no temperature support and IRMideaAC emitted no rows. The original experiment could use 56 of the 60 that emitted timings. The finale evaluation retains every attempted name. Counts below are individual untaught target temperatures, with each condition starting from its own teaching set.

| Temperatures taught | Timing noise | Mark bias | Seed | Right | Wrong | Abstain | No data |
|---|---:|---:|---|---:|---:|---:|---:|
| 18, 21, 28 | 4% | 0 µs | 1 | 262 | 0 | 218 | 16 |
| 18, 21, 28 | 4% | +80 µs | 1 | 262 | 0 | 218 | 16 |
| 18, 21, 28 | 8% | 0 or +80 µs | 1, each bias | 0 | 0 | 480 per condition | 16 per condition |
| 18, 21, 28 | 12% | 0 µs | 1, 2, 3 | 0 | 0 | 480 per seed | 16 per seed |
| 18, 19, 21, 24, 28 | 4% | 0 µs | 1 | 202 | 0 | 158 | 12 |
| 18, 19, 21, 24, 28 | 4% | +80 µs | 1 | 202 | 0 | 158 | 12 |
| 18, 19, 21, 24, 28 | 8% | 0 or +80 µs | 1, each bias | 0 | 0 | 360 per condition | 12 per condition |
| 18, 19, 21, 24, 28 | 12% | 0 µs | 1, 2, 3 | 0 | 0 | 360 per seed | 12 per seed |

Positive mark bias adds 80 µs to each mark and subtracts 80 µs from each gap. At 8% and 12%, the two-press and signal-quality checks rejected every usable target. The coverage cost matters for the demo. Until measured on two real remotes, the prediction ending is UNDECIDED.

## Comparison with the original experiment

At three taught temperatures and 4% jitter, the original script returned 304 correct, zero wrong and 144 abstentions. Thirty-eight encoders got every eligible target right. The evaluator checked the first timing stream against all 878 original labelled signals before scoring held-out targets. The finale solver kept 254 of the 304 original successes. Twenty-four fell outside the supported within-part mark shape, sixteen ended in an empty part, and ten had multiple fitting explanations that disagreed. It also answered eight formerly abstained targets correctly. This gives 262 correct at the stricter threshold. The original five-temperature, 12% run produced eleven wrong answers.

The revised test manifest SHA-256 is `8fd8387e7a267433f9513291b2547c3420a081539f42b8b3d456f49350996f16`. The first manifest was `4044558f61103a5c1ee91755a2ca7f94abc4d58ecac934e9c795c371ef7871a5`. Independent review found that its duplicate-sequence control abstained because it lacked an event type. The revised control supplies the event type and reaches the duplicate-sequence check. The original missing-metadata case remains covered. All 149 revised controls abstained, and the full rerun agreed with all 868 published encoder rows. [Per-encoder CSV](evidence/synthetic-by-encoder.csv)

To regenerate the full JSON report, including individual target outcomes and original-to-finale transitions, run from the checkout root.

```bash
.venv-finale/bin/python -m polyglot.predict.evaluate synthetic --output /tmp/polyglot-synthetic.json
```

## Final synthetic check procedure

The separate synthetic corpus was sealed at the start of the build. Its SHA-256 is `29e9d023cfc75a1cd08e01a8f5fe9f2181133288a69c3f9bd78c1b07567dafcb`. Freeze the production solver and framing code before opening it. Use any preassigned training and test split in the corpus. Where only temperatures are labelled, use two independent captures each at 18, 21 and 28°C for training and score every other supplied integer temperature strictly between them. An absent label is missing data. The solver process receives only the training pairs and target numbers.

For every case, retain the complete-part result, abstention, missing reference or error. Compare confident answers with the independently supplied reference, including any repeats. Report a wrong answer or an unscorable confident answer explicitly. The original sealed inputs and the measured outcome remain available for reruns. A later solver change requires new sealed inputs for another unseen claim.

At freeze `e0769d680562432bd667624368c437d9d8929d96`, the first sealed run scored 96 untaught targets across 12 synthetic signal families. **82 were exactly right, zero were wrong and 14 abstained.** Both reserved presses decoded to the same reference parts on every target using the original independent decoder. All 14 abstentions had competing supported explanations. Seven families answered all eight targets correctly. Family 4 answered one of eight. No solver or framing change followed access to the signals. The full check compares its rerun with the first-run record. [Original target-by-target results](evidence/sealed-predictions.json)
